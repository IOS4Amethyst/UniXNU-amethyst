// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opt-in (amethyst-touch-events=1 coordinates, =2 host-computing frames) Goodix poller, started by the Goodix
// stage after a valid identity read. It owns the SE0 engine and the touch DMA
// buffers for the rest of the boot (the caller retains them). Every 4 ms it
// samples the interrupt line (GPIO70, active low); when low it reads the event
// block (GoodixBerlinEvent.h) and, only when the head checksum is valid and the
// status is nonzero, acknowledges it with one zero byte, as the vendor driver does.
// Results go to two live rows (46 and 47) that BootLog copies every round.
// With sheng-touch-hid=1 (V30) the frame detector's press is published to TouchState
// (native_touch_*, seqlock) every frame while down and once on release; UniXNU's
// NativeHidInput turns it into Touch Screen reports for backboardd.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "AmethystTouchPower.h"

extern "C" {
#include "GeniSpi.h"
#include "../AmethystRest.h"
#include "GoodixBerlinSpi.h"
#include "GoodixBerlinEvent.h"
#include "GoodixBerlinIcInfo.h"
#include "GoodixBerlinFrame.h"
#include "GoodixBerlinDiff.h"
#include "GoodixContacts.h"
int amethyst_goodix_read(struct geni_spi *spi,uint32_t address,uint8_t *out,
    size_t bytes,uint8_t *tx,uint8_t *rx,size_t capacity);
int amethyst_goodix_write(struct geni_spi *spi,uint32_t address,const uint8_t *data,
    size_t bytes,uint8_t *tx,uint8_t *rx,size_t capacity);
void amethyst_touch_row_set(unsigned index,const char *format,...);
int amethyst_touch_events_start(struct geni_spi *spi,unsigned mode,const struct GoodixBerlinIcInfo *info);
int boot_log_export_put(uint32_t generation,uint32_t total,uint32_t offset,const void *data,uint32_t size)
    __attribute__((weak_import));
extern volatile uint32_t native_touch_seq,native_touch_count;
extern volatile int native_touch_xs[12],native_touch_ys[12],native_touch_ids[12];
void native_touch_published(void);
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));   // 1 while the panel sleeps (AmethystPanel.cpp)
extern volatile uint32_t amethyst_hid_events[8] __attribute__((weak_import));   // AmethystButtonsHid.cpp
volatile uint32_t amethyst_touch_hid_published,amethyst_touch_hid_downs,amethyst_touch_hid_shorts;
volatile int amethyst_touch_hid_last[2];
}

namespace {
struct geni_spi *engine;
uint32_t eventBlock=GoodixBerlinEventAddress;   // from IC_INFO touch_data_addr when it parsed
uintptr_t irqBase;
uint8_t tx[128],rx[128],block[GoodixBerlinEventBytes];
// Frame mode (V17): the firmware boots in host touch computing mode and holds
// GPIO70 low while a frame waits (V13/V14: low 97% because nothing cleared it).
uint32_t frameBlock;
struct GoodixBerlinFrameLayout layout;
size_t frameBytes;
uint8_t ftx[GoodixBerlinReadPrefix+GoodixBerlinFrameMax],frx[sizeof ftx],frame[GoodixBerlinFrameMax];
struct FrameStats {
    unsigned polls,lows,reads,readErrors,notReady,headBad,clears,clearErrors;
    struct GoodixBerlinFrameStats last;
    int16_t peak;unsigned peakIndex,peakFrame;   // largest grid value seen, where and when
    int16_t floor;unsigned floorIndex;            // smallest
} fstats;
GoodixDiffState diff;
bool paced=true;   // goodix_diff_pace sets the frame counts, unless a boot argument did
GoodixContacts contacts;
GoodixContactScreen screenHeld;
bool screenOff() {return &native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off,__ATOMIC_ACQUIRE);}
// The press row shows where the last six presses were, which on a keyboard is what was typed: only with amethyst-touch-log-presses=1.
// Otherwise the same row has counts of the contacts (GoodixContacts.h) and of late frames.
unsigned logPresses,lateFrames,longestGapUs,longestPublishUs;
// Frame recorder (V20): the last kRingFrames grids, exported through BootLog's export
// region every few seconds so the raw data can be studied off the phone. Blob:
// "AMTFRM01", u32 drv, sen, entry bytes, count, newest sequence, frames/s*100, 0;
// then count entries oldest first: u32 ms since start, u32 sequence, drv*sen LE16.
// V28: amethyst-touch-record-until=<s> stops recording that many seconds after the
// touch start, so the export holds a chosen window (V26/V27 false presses at ~58-99 s).
enum { kRingFrames=4096, kExportEvery=8000 };
uint64_t recordUntilMs;
// V35: amethyst-touch-record-press=<s> stops recording that many seconds after the first press, so the
// ring (4096 frames, ~48 s at 85 fps) holds the frames around the user's touches.
unsigned recordPressS;
// V55: amethyst-touch-record-button=1 keeps the last kRingFrames frames until a hardware button goes down (AmethystButtonsHid.cpp
// event 4), then stops and exports once: press volume right after a touch misbehaves and the export holds the ~48 s before it.
unsigned recordButton,recordButtonBase;
// gpu14: the Settings freeze (noise refusals climbing, presses stopped) came ~50 s after the button export. With
// amethyst-touch-record-noise=<n>, n or more noise refusals within 2 s (after a registered press) stop the recording 8 s later: the
// ring then holds ~40 s before the episode and its first 8 s. Either trigger stops it; the first one wins.
unsigned recordNoise,recordNoiseBase;uint64_t recordNoiseWindowMs;
uint8_t *ring;size_t entryBytes;unsigned ringCount,ringNext,sequence,exported,exportGeneration;
uint64_t startTicks,lastExportMs;int exportStatus;
uint64_t nowUs() {
    uint64_t t,f;
    __asm__ volatile("isb\nmrs %0, cntvct_el0" : "=r"(t));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f?t/f*1000000+t%f*1000000/f:0;
}
uint64_t nowMs() {
    uint64_t t,f;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f?(t-startTicks)*1000/f:0;
}
void ringPut(const uint8_t *grid,uint32_t ms) {
    if(!ring)return;
    uint8_t *e=ring+(size_t)ringNext*entryBytes;
    memcpy(e,&ms,4);memcpy(e+4,&sequence,4);
    memcpy(e+8,grid,entryBytes-8);
    ringNext=(ringNext+1)%kRingFrames;
    if(ringCount<kRingFrames)++ringCount;
    ++sequence;
}
void ringExport(uint64_t ms) {
    if(!ring || !boot_log_export_put || !ringCount)return;
    struct { char magic[8]; uint32_t drv,sen,entry,count,newest,rate,zero; } head;
    memcpy(head.magic,"AMTFRM01",8);
    head.drv=layout.drvNum;head.sen=layout.senNum;head.entry=(uint32_t)entryBytes;head.count=ringCount;
    head.newest=sequence-1;head.rate=ms?(uint32_t)((uint64_t)sequence*100000/ms):0;head.zero=0;
    const uint32_t total=(uint32_t)(sizeof head+(size_t)ringCount*entryBytes);
    const uint32_t generation=++exportGeneration;
    int rc=boot_log_export_put(generation,total,0,&head,sizeof head);
    uint32_t offset=sizeof head;
    const unsigned first=ringCount<kRingFrames?0:ringNext;
    // Oldest first: [first, end) then [0, first).
    const unsigned spans[2][2]={{first,ringCount<kRingFrames?ringCount:kRingFrames},{0,ringCount<kRingFrames?0:first}};
    for(unsigned s=0;s<2 && !rc;++s) {
        const uint32_t bytes=(uint32_t)((spans[s][1]-spans[s][0])*entryBytes);
        if(!bytes)continue;
        rc=boot_log_export_put(generation,total,offset,ring+(size_t)spans[s][0]*entryBytes,bytes);
        offset+=bytes;
    }
    exportStatus=rc;
    if(!rc)exported=sequence;
}

struct Stats {
    unsigned polls,irqs,reads,readErrors,badHeads,acks,ackErrors,touches,lifts,badPoints;
    unsigned minX,minY,maxX,maxY,maxCount;
    struct GoodixBerlinEvent last;
} stats;

uint32_t irqLevel() {
    uint32_t value;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(value) : "r"(irqBase+AmethystTlmmIo) : "memory");
    return value&1;
}
int acknowledge() {
    const uint8_t zero=0;
    size_t total=goodix_berlin_write_frame(eventBlock,&zero,1,tx,sizeof tx);
    if(!total)return GENI_ERR_PARAM;
    if(engine->se.rd(engine->se.ctx,SE_GENI_STATUS)&GENI_STATUS_M_ACTIVE)return GENI_ERR_IO;
    return geni_spi_transfer(engine,tx,rx,total,0);
}
void publish() {
    const struct GoodixBerlinEvent &e=stats.last;
    amethyst_touch_row_set(46,
        "AmethystTouch: ev @%x low=%u/%u rd=%u/%u bad=%u/%u ack=%u/%u down=%u up=%u max=%u x=%u-%u y=%u-%u\n",
        eventBlock,stats.irqs,stats.polls,stats.reads,stats.readErrors,stats.badHeads,stats.badPoints,stats.acks,stats.ackErrors,
        stats.touches,stats.lifts,stats.maxCount,stats.minX,stats.maxX,stats.minY,stats.maxY);
    amethyst_touch_row_set(47,
        "AmethystTouch: last st=%02x rq=%02x n=%u p0 id=%u t=%u x=%u y=%u w=%u p1 id=%u x=%u y=%u raw=%02x%02x%02x%02x%02x%02x%02x%02x\n",
        e.status,e.request,e.count,e.points[0].id,e.points[0].type,e.points[0].x,e.points[0].y,e.points[0].w,
        e.points[1].id,e.points[1].x,e.points[1].y,block[0],block[1],block[2],block[3],block[4],block[5],
        block[6],block[7]);
}
void handle() {
    int rc=amethyst_goodix_read(engine,eventBlock,block,sizeof block,tx,rx,sizeof tx);
    if(rc){++stats.readErrors;return;}
    ++stats.reads;
    struct GoodixBerlinEvent event;
    if(!goodix_berlin_event_parse(block,sizeof block,&event)){++stats.badHeads;stats.last=event;return;}
    if(event.status&0x80) {
        if(!event.pointsOk && event.count)++stats.badPoints;
        else if(!event.count)++stats.lifts;
        else {
            ++stats.touches;
            if(event.count>stats.maxCount)stats.maxCount=event.count;
            for(unsigned i=0;i<event.count;++i) {
                const GoodixBerlinContact &p=event.points[i];
                if(p.x<stats.minX)stats.minX=p.x;
                if(p.y<stats.minY)stats.minY=p.y;
                if(p.x>stats.maxX)stats.maxX=p.x;
                if(p.y>stats.maxY)stats.maxY=p.y;
            }
        }
    }
    stats.last=event;
    if(event.status) {
        if(acknowledge())++stats.ackErrors;
        else ++stats.acks;
    }
}
// V15: in coordinate mode GPIO70 idles high and its pulses are shorter than a
// 4 ms poll (0 of ~40000 samples low while the user tapped). Poll the 8-byte
// event head instead and read the whole block only when its status is set.
void worker(void *,wait_result_t) {
    publish();
    uint8_t head[GoodixBerlinEventHead];
    for(unsigned idle=0;;) {
        ++stats.polls;
        if(!irqLevel())++stats.irqs;
        int rc=amethyst_goodix_read(engine,eventBlock,head,sizeof head,tx,rx,sizeof tx);
        if(rc) {
            ++stats.readErrors;
            if(!(stats.readErrors&63))publish();
            IOSleep(50);
            continue;
        }
        if(head[0]) {
            handle();
            publish();
            IOSleep(stats.badHeads>stats.reads/2 && stats.badHeads>8?50:4);
            idle=0;
        } else {
            if(!(stats.polls&255))publish();
            IOSleep(++idle>2500?8:4);
        }
    }
}
}

void framePublish() {
    const GoodixDiffState &d=diff;
    amethyst_touch_row_set(46,
        "AmethystTouch: fr rd=%u/%u/%u act=%u pr=%u st=%u iso=%u ext=%d@%u now=%d@%u nz=%u/%u/%u ex=%d/%u/%u so=%u\n",
        fstats.reads,fstats.readErrors,fstats.notReady,d.active,d.presses,d.stuck,d.isolated,d.extreme,d.extremeIndex,d.peak,d.peakIndex,
        d.noisy,d.toodeep,d.relearn,exportStatus,exportGeneration,ringCount,screenHeld.hidden);   // so: contacts hidden, screen off
    if(!logPresses) {
        // tap: contacts that stayed put, by length (<40, <60, <100, <200 ms, longer). jump: a contact at rest moved 1.5 nodes in one
        // frame (two fingers taken for one; must stay 0). slid: short contacts that ended over a node away. split: jumps prevented.
        // light: presses begun by a light tap, and dips that deep which ended without a press.
        // late: frames more than 15 ms apart while touched. gap, pub: the longest such gap and hand-over to the HID driver, in us.
        const GoodixContactStats &c=contacts.stats;
        amethyst_touch_row_set(47,
            "AmethystTouch: tap=%u/%u/%u/%u/%u ov=%u jump=%u slid=%u split=%u ro=%u/%u/%u late=%u gap=%u pub=%u light=%u/%u\n",
            c.taps[0],c.taps[1],c.taps[2],c.taps[3],c.taps[4],c.overlaps,c.jumps,c.slid,d.splits,d.rollovers,d.pairs,d.promotions,
            lateFrames,longestGapUs,longestPublishUs,d.lights,d.faint);
        return;
    }
    // Presses in order: newest is (pr-1)%6. index = node of the strongest diff, value signed.
    amethyst_touch_row_set(47,
        "AmethystTouch: press %d ro=%u/%u/%u %u,%u:%d %u,%u:%d %u,%u:%d %u,%u:%d %u,%u:%d %u,%u:%d\n",
        d.pressed+d.two.down,d.rollovers,d.pairs,d.promotions,d.ring[0].row16,d.ring[0].col16,d.ring[0].value,d.ring[1].row16,d.ring[1].col16,d.ring[1].value,
        d.ring[2].row16,d.ring[2].col16,d.ring[2].value,d.ring[3].row16,d.ring[3].col16,d.ring[3].value,
        d.ring[4].row16,d.ring[4].col16,d.ring[4].value,d.ring[5].row16,d.ring[5].col16,d.ring[5].value);
}
int frameClear() {
    const uint8_t zero=0;
    size_t total=goodix_berlin_write_frame(frameBlock,&zero,1,ftx,sizeof ftx);
    if(!total)return GENI_ERR_PARAM;
    if(engine->se.rd(engine->se.ctx,SE_GENI_STATUS)&GENI_STATUS_M_ACTIVE)return GENI_ERR_IO;
    return geni_spi_transfer(engine,ftx,frx,total,0);
}
bool hidEnabled,hidDown;
// V54: contact identifiers cycle through 1..hidIds (amethyst-touch-ids=N, 1..200; default 8). V30-V53 gave every press the next of 1..200,
// and iOS stopped taking touches after a few dozen presses (V52: 37 downs, V52b: ~30) while the kernel delivered every press and release:
// real controllers reuse a few small identifiers, and the climbing ones ran past what iOS keeps per touch path.
unsigned hidIds=8;
// The fingers down (or none) to TouchState. GoodixContacts.h gives each press the next identifier of 1..hidIds, so iOS sees a new
// touch, and keeps it from down to lift. A rollover (GoodixBerlinDiff.h) replaces the finger in one report: the new identifier goes
// down and NativeHidInput lifts the old one. Two fingers (tune.rollover = 2) are two entries.
void hidPublish() {
    GoodixContactReport report;
    goodix_contacts_report(&contacts,&diff,&report);
    goodix_contacts_screen(&screenHeld,&contacts,screenOff(),&report);
    if(!report.count && !hidDown)return;
    const uint64_t began=nowUs();
    uint32_t seq=__atomic_load_n(&native_touch_seq,__ATOMIC_RELAXED);
    __atomic_store_n(&native_touch_seq,seq+1,__ATOMIC_RELEASE);
    __asm__ volatile("dmb ish" ::: "memory");
    for(unsigned k=0;k<report.count;++k) {
        int x,y;goodix_diff_screen(&diff,&report.at[k],&x,&y);   // live past the tap slop (GoodixDiffSlop)
        native_touch_xs[k]=x;native_touch_ys[k]=y;native_touch_ids[k]=report.id[k];
        if(!k){amethyst_touch_hid_last[0]=x;amethyst_touch_hid_last[1]=y;}
    }
    native_touch_count=report.count;
    __asm__ volatile("dmb ish" ::: "memory");
    __atomic_store_n(&native_touch_seq,seq+2,__ATOMIC_RELEASE);
    native_touch_published();
    hidDown=report.count!=0;
    const uint64_t took=nowUs()-began;
    if(took>longestPublishUs)longestPublishUs=(unsigned)took;
    amethyst_touch_hid_downs=contacts.stats.downs;
    amethyst_touch_hid_shorts=diff.shorts;
    amethyst_touch_hid_published=amethyst_touch_hid_published+1;
}
// A frame is about 2.9 ms on the wire and one comes every 6 ms, finger or not: polling for it kept 46 % of a CPU busy for the whole
// boot (kaud86-kaud101, thread "-" t283). No leeway: the timer's usual slack for kernel threads would add up to 0.4 ms per frame.
int sleepEvent;
void wireSleep(void *,unsigned us) {
    assert_wait_timeout_with_leeway(&sleepEvent,THREAD_UNINT,TIMEOUT_URGENCY_SYS_CRITICAL,us,0,NSEC_PER_USEC);
    thread_block(THREAD_CONTINUE_NULL);
}
// /chosen amethyst-touch-sleep=1: once the screen has been off for two seconds the controller stays in reset. It scans at full rate
// otherwise, screen or not (15 to 25 mA on the K90 port, which uses the vendor's sleep command; that one needs a reset to end too).
// Waking is the start sequence of AmethystTouchGoodixStage.cpp: reset up, 4 ms, the boot option, 100 ms for the firmware. It begins with
// the panel's own 130 ms of waking up.
extern "C" bool amethyst_chosen_u32(const char *name,uint32_t *value);
namespace {
volatile uint32_t *resetIo;
unsigned touchSleep;
}
// [0] switch, [1] sleeps, [2] wakes, [3] starts repeated, [4] gave up, [5] how long the newest wake took (ms). The [rest] row, AmethystPanel.cpp.
extern "C" {volatile uint32_t amethyst_touch_rest[6];}
namespace {
void restCount(unsigned at) {amethyst_touch_rest[at]=amethyst_touch_rest[at]+1;}
void resetLine(bool up) {*resetIo=up?2:0;__asm__ volatile("dsb sy" ::: "memory");}
// The first frame after the start: up to a quarter second. Its contents are left alone.
bool frameComes() {
    for(unsigned i=0;i<250;++i) {
        if(!irqLevel() && !amethyst_goodix_read(engine,frameBlock,frame,1,ftx,frx,sizeof ftx) && (frame[0]&0x80)){frameClear();return true;}
        IOSleep(1);
    }
    return false;
}
void touchWake() {
    const uint64_t began=nowMs();
    for(unsigned round=0;;++round) {
        if(round){resetLine(false);IOSleep(20);}
        resetLine(true);
        IOSleep(AmethystResetSettleMs);
        uint8_t confirm[GoodixBerlinConfirmBytes],echo[GoodixBerlinConfirmBytes];
        memset(confirm,GoodixBerlinConfirmValue,sizeof confirm);
        bool confirmed=false;
        for(unsigned i=0;i<3 && !confirmed;++i) {
            if(i)IOSleep(5);
            memset(echo,0,sizeof echo);
            if(amethyst_goodix_write(engine,GoodixBerlinBootOptionAddress,confirm,sizeof confirm,ftx,frx,sizeof ftx) ||
               amethyst_goodix_read(engine,GoodixBerlinBootOptionAddress,echo,sizeof echo,ftx,frx,sizeof ftx))break;
            confirmed=!memcmp(confirm,echo,sizeof echo);
        }
        IOSleep(AmethystFirmwareBootMs);
        if(frameComes())break;
        if(round==4){restCount(4);break;}   // the next lock and unlock tries again
        restCount(3);
    }
    amethyst_touch_rest[5]=(uint32_t)(nowMs()-began);restCount(2);
}
}
void frameWorker(void *,wait_result_t) {
    thread_set_thread_name(current_thread(),"amethyst-touch");
    unsigned spin=0;
    if(!PE_parse_boot_argn("amethyst-touch-spin",&spin,sizeof spin) || spin!=1)engine->sleep_us=wireSleep;
    framePublish();
    uint64_t lastFrameUs=0,touchedUs=0;
    bool awake=false;   // something touched the panel in the last 5 s: every frame counts; otherwise about every second one will do
    uint64_t offSince=0;
    for(;;) {
        if(touchSleep) {
            if(!screenOff())offSince=0;
            else if(!offSince)offSince=nowMs()|1;
            else if(nowMs()-offSince>=2000 && !hidDown) {
                resetLine(false);
                restCount(1);
                while(screenOff())amethyst_rest_sleep(60,AMETHYST_REST_THERMAL);
                touchWake();
                offSince=0;lastFrameUs=0;touchedUs=nowUs();
            }
        }
        ++fstats.polls;
        if(irqLevel()) {
            if(!(fstats.polls&255))framePublish();
            IOSleep(awake?1:4);
            continue;
        }
        ++fstats.lows;
        // The line is still low for a while after a frame was cleared. Reading the whole frame block to find that out took 3 ms, and with
        // the 4 ms sleep after it every second frame was lost (kaud115: 160 reads and 85 frames a second). So its first byte comes first.
        int rc=amethyst_goodix_read(engine,frameBlock,frame,1,ftx,frx,sizeof ftx);
        if(!rc && !(frame[0]&0x80)) {
            ++fstats.notReady;
            IOSleep(awake?1:4);
            continue;
        }
        if(!rc)rc=amethyst_goodix_read(engine,frameBlock,frame,frameBytes,ftx,frx,sizeof ftx);
        if(rc) {
            ++fstats.readErrors;
            if(!(fstats.readErrors&63))framePublish();
            IOSleep(50);
            continue;
        }
        ++fstats.reads;
        if(!(frame[0]&0x80)) {            // line low but no frame: do not write
            ++fstats.notReady;
            if(!(fstats.notReady&63))framePublish();
            IOSleep(4);
            continue;
        }
        goodix_berlin_frame_analyze(frame,frameBytes,&layout,&fstats.last);
        if(!fstats.last.headOk)++fstats.headBad;
        bool press=false;
        if(fstats.last.gridOk) {
            // The detector tells a moving finger from the next one by how far it got in this time.
            const uint64_t at=nowUs(),gap=lastFrameUs?at-lastFrameUs:0;
            lastFrameUs=at;
            diff.frameUs=gap>1000000?1000000:(uint32_t)gap;
            if(diff.pressed && gap>15000){++lateFrames;if(gap>longestGapUs)longestGapUs=diff.frameUs;}
            if(paced)goodix_diff_pace(&diff);
            press=goodix_diff_frame(&diff,frame+goodix_berlin_frame_grid_offset(&layout));
            if(diff.pressed || diff.candidate || diff.lightFrames)touchedUs=at;
            awake=touchedUs && at-touchedUs<5000000;
            if(hidEnabled)hidPublish();
            if(recordPressS && !recordUntilMs && diff.presses)recordUntilMs=nowMs()+(uint64_t)recordPressS*1000;
            // gpu11: the power press that wakes the screen came before any touch and froze an idle ring. Button presses
            // before the first registered press only move the base; the first one after it stops the recording.
            if(recordButton && !recordUntilMs && &amethyst_hid_events) {
                if(!diff.presses)recordButtonBase=amethyst_hid_events[4];
                else if(amethyst_hid_events[4]!=recordButtonBase)recordUntilMs=nowMs();
            }
            if(recordNoise && !recordUntilMs && diff.presses) {
                const uint64_t t=nowMs();
                if(t-recordNoiseWindowMs>=2000) {
                    if(recordNoiseWindowMs && diff.noisy-recordNoiseBase>=recordNoise)recordUntilMs=t+8000;
                    recordNoiseWindowMs=t;recordNoiseBase=diff.noisy;
                }
            }
            if(!recordUntilMs || nowMs()<recordUntilMs)
                ringPut(frame+goodix_berlin_frame_grid_offset(&layout),(uint32_t)nowMs());
            if(fstats.last.max>fstats.peak){fstats.peak=fstats.last.max;fstats.peakIndex=fstats.last.maxIndex;fstats.peakFrame=fstats.reads;}
            if(fstats.last.min<fstats.floor){fstats.floor=fstats.last.min;fstats.floorIndex=fstats.last.minIndex;}
        }
        if(frameClear())++fstats.clearErrors;
        else ++fstats.clears;
        if(press || !(fstats.reads&15))framePublish();
        const uint64_t ms=nowMs();
        if(ms-lastExportMs>=kExportEvery && sequence!=exported && ((!recordButton && !recordNoise) || recordUntilMs)){lastExportMs=ms;ringExport(ms);framePublish();}
        // Screen off: about 15 frames a second keep the detector's baseline; each frame wakes a core.
        if(screenOff() && &amethyst_rest_sleep)amethyst_rest_sleep(60,AMETHYST_REST_TOUCH);
        else IOSleep(screenOff()?60:awake?1:4);
    }
}

// Returns 0 when the poller owns the engine (caller must retain mappings and buffers).
extern "C" int amethyst_touch_events_start(struct geni_spi *spi,unsigned mode,const struct GoodixBerlinIcInfo *info) {
    uint32_t eventAddress=info?info->touchDataAddress:GoodixBerlinEventAddress;
    if(mode==2) {
        if(!info || !info->frameDataAddress) {
            amethyst_touch_row_set(46,"AmethystTouch: fr stopped: no IC_INFO frame address\n");
            return -22;
        }
        layout.headLen=info->frameHeadLen;layout.attrLen=info->fwAttrLen;layout.logLen=info->fwLogLen;
        layout.drvNum=info->drvNum;layout.senNum=info->senNum;
        frameBytes=goodix_berlin_frame_bytes(&layout);
        frameBlock=info->frameDataAddress;
        if(!frameBytes) {
            amethyst_touch_row_set(46,"AmethystTouch: fr stopped: layout h%u a%u l%u %ux%u\n",
                layout.headLen,layout.attrLen,layout.logLen,layout.drvNum,layout.senNum);
            return -22;
        }
    }
    IODeviceMemory *memory=IODeviceMemory::withRange(
        AmethystTlmmBase+AmethystPinIrq*AmethystTlmmStride,AmethystTlmmStride);
    IOMemoryMap *map=memory?memory->map(kIOMapInhibitCache):nullptr;
    if(memory)memory->release();
    if(!map || !map->getVirtualAddress()) {
        if(map)map->release();
        amethyst_touch_row_set(46,"AmethystTouch: ev stopped: irq map failed\n");
        return -12;
    }
    irqBase=map->getVirtualAddress();   // kept for the life of the boot
    engine=spi;
    eventBlock=eventAddress;
    memset(&stats,0,sizeof stats);
    stats.minX=stats.minY=0xffff;
    memset(&fstats,0,sizeof fstats);
    fstats.peak=INT16_MIN;fstats.floor=INT16_MAX;
    // On unless the boot argument says otherwise (PE_parse_boot_argn leaves the value alone when it is absent).
    unsigned hid=1;PE_parse_boot_argn("sheng-touch-hid",&hid,sizeof hid);
    hidEnabled=mode==2 && hid==1;
    {unsigned ids=0;if(PE_parse_boot_argn("amethyst-touch-ids",&ids,sizeof ids) && ids>=1)hidIds=ids>200?200:ids;}
    goodix_contacts_reset(&contacts,hidIds);
    PE_parse_boot_argn("amethyst-touch-log-presses",&logPresses,sizeof logPresses);
    goodix_diff_reset(&diff,mode==2?layout.drvNum:0,mode==2?layout.senNum:0);
    // Typing latency (GoodixBerlinDiff.h GoodixDiffTuning): frames to start a press (default 3), weak frames to end a moving
    // press (3) or a tap (2), and a second finger: 2 a second contact (pinch; the default here), 1 the typing rollover, 0 ignored.
    // Out-of-range values keep the default.
    {
        unsigned v=0;
        diff.tune.rollover=2;
        if(PE_parse_boot_argn("amethyst-touch-hold",&v,sizeof v) && v>=1 && v<=8){diff.tune.hold=v;paced=false;}
        if(PE_parse_boot_argn("amethyst-touch-release",&v,sizeof v) && v>=1 && v<=8){diff.tune.release=v;paced=false;}
        if(PE_parse_boot_argn("amethyst-touch-tap-release",&v,sizeof v) && v>=1 && v<=8){diff.tune.tapRelease=v;paced=false;}
        if(PE_parse_boot_argn("amethyst-touch-rollover",&v,sizeof v) && v<=2)diff.tune.rollover=v;
        // amethyst-touch-light=N: depth of a light tap (GoodixDiffLight); 0: light taps are ignored, as before.
        if(PE_parse_boot_argn("amethyst-touch-light",&v,sizeof v) && (!v || (v>=350 && v<=600)))diff.tune.light=v;
        // amethyst-touch-split=0: a contact may jump to another finger again, as before (goodix_diff_reaches).
        if(PE_parse_boot_argn("amethyst-touch-split",&v,sizeof v) && v<=1)diff.tune.split=v;
    }
    unsigned record=0;
    // V20: exporting from this thread while iOS read its root froze userspace at the
    // first UI frame; the recorder is now opt-in (amethyst-touch-record=1) for bench use.
    if(mode==2 && PE_parse_boot_argn("amethyst-touch-record",&record,sizeof record) && record==1) {
        entryBytes=8+2u*layout.drvNum*layout.senNum;
        ring=static_cast<uint8_t *>(IOMallocData(kRingFrames*entryBytes));   // kept for the boot
        ringCount=ringNext=sequence=exported=exportGeneration=0;
        uint64_t t;__asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));startTicks=t;lastExportMs=0;exportStatus=ring?0:-12;
        unsigned until=0;
        if(PE_parse_boot_argn("amethyst-touch-record-until",&until,sizeof until))recordUntilMs=(uint64_t)until*1000;
        PE_parse_boot_argn("amethyst-touch-record-press",&recordPressS,sizeof recordPressS);
        PE_parse_boot_argn("amethyst-touch-record-button",&recordButton,sizeof recordButton);
        recordButton=recordButton==1;
        PE_parse_boot_argn("amethyst-touch-record-noise",&recordNoise,sizeof recordNoise);
        recordButtonBase=&amethyst_hid_events?amethyst_hid_events[4]:0;
    }
    uint32_t sleeps=0;
    if(mode==2 && &amethyst_rest_sleep && amethyst_chosen_u32("amethyst-touch-sleep",&sleeps) && sleeps==1) {
        IODeviceMemory *line=IODeviceMemory::withRange(AmethystTlmmBase+AmethystPinReset*AmethystTlmmStride,AmethystTlmmStride);
        IOMemoryMap *lineMap=line?line->map(kIOMapInhibitCache):nullptr;
        if(line)line->release();
        if(lineMap && lineMap->getVirtualAddress()) {   // kept for the life of the boot
            resetIo=reinterpret_cast<volatile uint32_t *>(uintptr_t(lineMap->getVirtualAddress())+AmethystTlmmIo);
            amethyst_touch_rest[0]=touchSleep=1;
        }
    }
    thread_t thread;
    kern_return_t rc=kernel_thread_start(mode==2?frameWorker:worker,nullptr,&thread);
    if(rc!=KERN_SUCCESS) {
        amethyst_touch_row_set(46,"AmethystTouch: ev stopped: thread rc=%d\n",rc);
        return -12;
    }
    thread_deallocate(thread);
    return 0;
}
