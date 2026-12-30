// SPDX-License-Identifier: BSD-2-Clause-Patent
// Amethyst: the AMOLED panel's brightness and power through DSI0's command path, ported from asteroids' package/PanelProbe.cpp (T37,
// the Nothing Phone (3a), the same SM7635 "volcano" display block). Boot argument amethyst-panel=<n>:
//   1  read-only: map DSI0 and record its registers (the [panel] row)
//   2  mode 1, then a visible brightness test: full, low, then amethyst-panel-level=<1..4095> (default 2048), 2 s apart
//   3  mode 1, then the iOS brightness service (AmethystBacklight.cpp): iOS sets the level; level 0 turns the panel off (display off,
//      sleep in) and the next level above 0 turns it on again (sleep out, display on, the level)
//   4  mode 1, then a panel off/on test: display off and sleep in for 3 s, then sleep out, display on and full brightness
// The panel is Xiaomi's o16u (AMOLED, DSC, video mode; dsi-panel-o16u-42-02-0a-dsc-vid.dtsi and its 36-0d-0b siblings) on DSI0 at
// 0x0ae94000 (volcano-sde-common.dtsi mdss_dsi0, qcom,dsi-ctrl-hw-v2.8), which the boot loader left scanning out. Its backlight is
// bl_ctrl_dcs: DCS 0x51 with two bytes, high byte first (qcom,mdss-dsi-bl-inverted-dbv), 8..4095 (amethyst-sde-display.dtsi); its off
// sequence is 28 then 10 (120 ms), its on sequence ends 11 (120 ms) then 29.
// A command goes out through the controller's TPG command FIFO, written word by word, with no DMA buffer and so no display SMMU
// mapping: the path the downstream driver (display-drivers msm/dsi, dsi_ctrl_hw_cmn_kickoff_fifo_command) uses when the display
// belongs to another VM. In video mode the transfer is scheduled for the first vertical front porch line (dsi_configure_command_scheduling:
// a trigger close to the active area can leave the engine waiting), the software trigger starts it, and INT_CTRL bit 0 (DMA done)
// ends it; then the FIFO and the trigger setup are reset as dsi_ctrl_hw_22_reset_trigger_controls does.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <libkern/OSReturn.h>
#include "AmethystDisplayAudit.h"
#include "AmethystMemoryAudit.h"
#include "AmethystMemoryRest.h"
#include "AmethystSleepReport.h"
#include "AmethystRestReport.h"
#include "AmethystTouchPower.h"
#include "QcomRpmh.h"
#include "../AmethystRest.h"
extern "C" OSReturn OSKextRegisterBoardClasses(const char *, void (*)(void)) __attribute__((weak_import));

// [0] stage (1 mapped, 2 test done, 3 service started, 4 service published, negative: the step that failed), [1] HW_VERSION, [2] DSI_CTRL,
// [3] COMMAND_MODE_DMA_CTRL, [4] TRIG_CTRL, [5] INT_CTRL, [6] VIDEO_MODE_ACTIVE_V, [7] CLK_CTRL, [8] commands sent, [9] commands that
// timed out, [10] last command's time (us), [11] last level written, [12] panel state (1 on, 0 off), [13] brightness requests from iOS,
// [14] last error, [15] the scheduled line
extern "C" {volatile int32_t native_panel_stats[16];}
// The kernel's screen-off flag (native-armcpu-platform-hooks.patch): ArmCpu's idle power-down reads it. The [screen] row: times the
// screen went off, whole time off so far, and since when it is off (mach time, 0 while on).
extern "C" volatile uint32_t native_legacy_panel_off;
extern "C" volatile uint32_t amethyst_touch_rest[6] __attribute__((weak_import));    // AmethystTouchEvents.cpp
extern "C" volatile uint32_t amethyst_rest_stats[3] __attribute__((weak_import));    // CpuFreqProbe.cpp
extern "C" volatile uint32_t native_gpu_off_rest[4] __attribute__((weak_import));    // GpuPowerProbe.cpp
// AmethystDpuScanout.h: stops and starts the picture output.
extern "C" bool native_board_scan_pause(void) __attribute__((weak_import));
extern "C" bool native_board_scan_resume(void) __attribute__((weak_import));
extern "C" {volatile uint32_t amethyst_screen_offs; volatile uint64_t amethyst_screen_off_total, amethyst_screen_off_since;}
// The display hardware's state (AmethystDisplayAudit.h, the [display] rows): 0 screen on, 1 off for 10 s, 2 off for 60 s, 3 on again for
// 5 s; frames per second measured over a second at each.
static struct amethyst_audit gAudits[4];
static uint32_t gAuditFps[4];
static struct amethyst_memory gMemory[4];   // the [memory0..3] rows, taken with gAudits
static struct amethyst_sleep_report gSleepReport[2];   // [sleep block0..1]: screen off for 10 s and for 60 s
static struct amethyst_disp_votes gDispVotes;          // [display votes]
static volatile int32_t gSleepAsk[2];                  // the two messages' results (1: not sent)
extern "C" const QcomSmem *amethyst_shared_smem(void) __attribute__((weak_import));
extern "C" volatile int32_t amethyst_audio_rest[8] __attribute__((weak_import));          // AmethystAudioProbe.cpp
extern "C" volatile int nw_wifi_power_save_result[3] __attribute__((weak_import));        // nw_mainline.c
#define REST_AUDIO(i) (&amethyst_audio_rest ? amethyst_audio_rest[i] : 0)
extern "C" volatile unsigned lx_mmio_refused __attribute__((weak_import));                 // lx_rt.c: register accesses stopped while the Wi-Fi chip slept
extern "C" volatile int nw_wifi_doze_result[8] __attribute__((weak_import));              // nw_doze.c
#define REST_WIFI(i) (&nw_wifi_power_save_result ? nw_wifi_power_save_result[i] : 0)
extern "C" int amethyst_shared_aoss(const char *message) __attribute__((weak_import));   // AmethystWpssRemote.cpp
static int32_t gAuditState;     // 1 running, 2 done, negative: failed
// Where the audit is (kaud133 gave no rows and no reason): 1 mapping, 2 waiting, 3 reading, 4 counting frames; and how often it woke up.
static volatile uint32_t gAuditStep, gAuditTurns;

namespace {
constexpr uint64_t kDsi0 = 0x0ae94000, kDsiBytes = 0x1000;
constexpr uint32_t kHwVersion = 0x000, kCtrl = 0x004, kActiveV = 0x028, kDmaCtrl = 0x03c, kDmaLength = 0x04c, kTrigCtrl = 0x084,
                   kSwTrigger = 0x090, kScheduleCtrl = 0x100, kScheduleCtrl2 = 0x104, kIntCtrl = 0x110, kClkCtrl = 0x11c,
                   kTpgCtrl = 0x15c, kTpgInit = 0x17c, kTpgFifoReset = 0x1ec;
constexpr uint32_t kMaxLevel = 4095, kMinLevel = 8, kTimeoutUs = 50000;

IOMemoryMap *gMap;
volatile uint32_t *gDsi;
IOLock *gLock;

uint32_t rd(uint32_t reg) {return gDsi[reg / 4];}
void wr(uint32_t reg, uint32_t value) {gDsi[reg / 4] = value; __asm__ volatile("dsb sy" ::: "memory");}
void fail(int step, int error) {native_panel_stats[14] = error; native_panel_stats[0] = -step;}

void snapshot() {
    native_panel_stats[1] = (int32_t)rd(kHwVersion);
    native_panel_stats[2] = (int32_t)rd(kCtrl);
    native_panel_stats[3] = (int32_t)rd(kDmaCtrl);
    native_panel_stats[4] = (int32_t)rd(kTrigCtrl);
    native_panel_stats[5] = (int32_t)rd(kIntCtrl);
    native_panel_stats[6] = (int32_t)rd(kActiveV);
    native_panel_stats[7] = (int32_t)rd(kClkCtrl);
}

volatile uint32_t *mapRegisters(uint64_t base, uint64_t bytes) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;   // kept until the reboot
    if (memory) memory->release();
    return map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
}
volatile uint32_t *gClocks;     // DISP_CC

// The display hardware while the panel sleeps: /chosen u32 "amethyst-display-off" 0 (or missing) keeps it running, 1 stops the picture
// output and the DSI host, 2 also stops the display's clocks. Under gLock. gRest: [0] level, [1] stops, [2] starts, [3] output did not stop,
// [4] a clock did not stop, [5] clocks that did not start, [6] starts that needed a second DSI reset, [7] starts without a picture,
// [8] last start (us), [9] clocks stopped last.
volatile uint32_t gRest[10];
uint32_t gSavedCtrl;
bool gPaused;
constexpr uint32_t kReset = 0x118;

uint32_t clockRead(void *, uint32_t offset) {return gClocks[offset / 4];}
void clockWrite(void *, uint32_t offset, uint32_t value) {gClocks[offset / 4] = value; __asm__ volatile("dsb sy" ::: "memory");}
void clockWait(void *, uint32_t us) {IODelay(us);}
const struct amethyst_gate gGate = {nullptr, clockRead, clockWrite, clockWait};

void resetDsi() {
    wr(kReset, 1);
    IOSleep(1);
    wr(kReset, 0);
}
void displayRest() {
    if (!gRest[0] || gPaused || !&native_board_scan_pause || !&native_board_scan_resume) return;
    if (!native_board_scan_pause()) {gRest[3] = gRest[3] + 1; return;}
    gPaused = true;
    gRest[1] = gRest[1] + 1;
    gSavedCtrl = rd(kCtrl);
    wr(kCtrl, gSavedCtrl & ~7u);     // the host, its video and its command engine
    resetDsi();
    gRest[9] = 0;
    if (gRest[0] < 2 || !gClocks) return;
    gRest[9] = amethyst_gate_off(&gGate);
    if (!gRest[9]) gRest[4] = gRest[4] + 1;
}
void displayWake() {
    if (!gPaused) return;
    const uint64_t began = mach_absolute_time();
    if (gRest[9]) gRest[5] = gRest[5] | amethyst_gate_on(&gGate, gRest[9]);
    wr(kCtrl, gSavedCtrl);
    if (!native_board_scan_resume()) {
        gRest[6] = gRest[6] + 1;
        wr(kCtrl, gSavedCtrl & ~7u);
        resetDsi();
        wr(kCtrl, gSavedCtrl);
        if (!native_board_scan_resume()) gRest[7] = gRest[7] + 1;
    }
    gPaused = false;
    gRest[2] = gRest[2] + 1;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    gRest[8] = uint32_t(ns / 1000);
}

// The memory's speed while the panel sleeps (AmethystMemoryRest.h). gMemVote: [0] switch, [1] votes low, [2] votes awake, [3] failed, [4] last
// error, [5] last vote (us), [6] the low command, [7] the awake command, [8] awake votes that needed another try. Under gLock. The votes go
// through the touch driver's command slot, which it only uses while it starts; a slot in use is left alone.
volatile uint32_t gMemVote[9];
volatile uint32_t *gRsc;
QcomRscLayout gRscLayout;
uint32_t gMemAddress;
bool gMemLow;

int sendMemoryVote(uint32_t value) {
    const uint32_t tcs = AMETHYST_RSC_TCS_OFFSET, base = tcs + gRscLayout.tcs_stride * AMETHYST_RSC_ACTIVE_TCS;
    auto get = [](uint32_t at) {return gRsc[at / 4];};
    auto put = [&](const QcomRpmhWrite *w, unsigned n) {
        for (unsigned i = 0; i < n; ++i) {gRsc[(tcs + w[i].offset) / 4] = w[i].value; __asm__ volatile("dsb sy" ::: "memory");}
    };
    if (!(get(base + gRscLayout.status) & 1) || get(base + gRscLayout.control) || get(base + gRscLayout.cmd_enable)) return -16;
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(&gRscLayout, AMETHYST_RSC_ACTIVE_TCS, &gMemAddress, &value, 1, writes, 16);
    if (!n) return -22;
    const uint64_t began = mach_absolute_time();
    put(writes, n);
    bool done = false;
    for (unsigned i = 0; i < 2000 && !done; ++i) {
        done = get(base + gRscLayout.cmd_data + 4) & (1u << 16) && get(base + gRscLayout.status) & 1;
        if (!done) IODelay(10);
    }
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    gMemVote[5] = uint32_t(ns / 1000);
    if (!done) return -110;     // the slot stays busy: every later vote is refused, nothing is overwritten under way
    put(writes, qcom_rpmh_finish(&gRscLayout, AMETHYST_RSC_ACTIVE_TCS, writes, 16));
    return 0;
}
void memoryRest() {
    if (!gMemVote[0] || gMemLow) return;
    const int rc = sendMemoryVote(gMemVote[6]);
    if (rc) {gMemVote[3] = gMemVote[3] + 1; gMemVote[4] = uint32_t(rc);}
    if (rc && rc != -110) return;
    gMemLow = true;             // also after a timeout: it may still arrive
    gMemVote[1] = gMemVote[1] + 1;
}
void memoryWake() {
    if (!gMemLow) return;
    int rc = -1;
    for (unsigned i = 0; i < 5 && rc; ++i) {
        if (i) {gMemVote[8] = gMemVote[8] + 1; IOSleep(2);}
        rc = sendMemoryVote(gMemVote[7]);
    }
    if (rc) {gMemVote[3] = gMemVote[3] + 1; gMemVote[4] = uint32_t(rc); return;}   // still low: tried again at the next wake
    gMemLow = false;
    gMemVote[2] = gMemVote[2] + 1;
}
void memoryPrepare() {
    volatile uint32_t *db = mapRegisters(AMETHYST_CMD_DB_BASE, AMETHYST_CMD_DB_BYTES);
    gRsc = mapRegisters(AMETHYST_RSC_DRV2, 0x10000);
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(AMETHYST_CMD_DB_BYTES));
    struct amethyst_bcm bcm = {};
    int rc = -12;
    if (db && gRsc && copy) {
        for (uint32_t i = 0; i < AMETHYST_CMD_DB_BYTES; i += 4) {const uint32_t word = db[i / 4]; memcpy(copy + i, &word, 4);}
        rc = amethyst_bcm_find(copy, AMETHYST_CMD_DB_BYTES, "MC0", &bcm);
        gRscLayout = qcom_rsc_layout(gRsc[0]);
    }
    if (copy) IOFreeData(copy, AMETHYST_CMD_DB_BYTES);
    if (!rc) {gMemVote[6] = amethyst_memory_vote(&bcm, AMETHYST_MEMORY_LOW); gMemVote[7] = amethyst_memory_vote(&bcm, AMETHYST_MEMORY_AWAKE); gMemAddress = bcm.address;}
    if (!rc && (!gMemVote[6] || !gMemVote[7])) rc = -34;
    if (rc) gMemVote[4] = uint32_t(rc);
    else gMemVote[0] = 1;
}

// One packet through the TPG FIFO: words is the header word (data0, data1, data type, flags) and the payload words; bytes is what the
// controller sends (header plus the payload padded to a word). High speed unless lp. Returns 0, or -1 when DMA done never came.
int sendPacket(const uint32_t *words, unsigned count, bool lp) {
    const uint64_t began = mach_absolute_time();
    // Software trigger for the command DMA (DMA_TRG_MUX 0, DMA_TRIGGER_SEL 4).
    wr(kTrigCtrl, (rd(kTrigCtrl) & ~((1u << 16) | 0xfu)) | 0x4u);
    // The first line of the vertical front porch: VIDEO_MODE_ACTIVE_V holds the active area's end line in its upper half.
    const uint32_t line = ((rd(kActiveV) >> 16) & 0xffffu) + 1;
    native_panel_stats[15] = (int32_t)line;
    wr(kScheduleCtrl, (1u << 28) | line);
    wr(kCtrl, rd(kCtrl) | (1u << 2));                 // the command engine, beside the video engine
    wr(kIntCtrl, (rd(kIntCtrl) & ~((1u << 24) | (1u << 28))) | 1u);   // clear a stale DMA done (bit 0 is write-1-to-clear)
    wr(kTpgCtrl, (1u << 1) | (1u << 2) | (3u << 16));
    for (unsigned i = 0; i < count; ++i) wr(kTpgInit, words[i]);
    if (count & 1) wr(kTpgInit, 0);
    uint32_t dma = rd(kDmaCtrl) & ~((1u << 31) | (1u << 30));
    dma = lp ? (dma | (1u << 26)) : (dma & ~(1u << 26));
    wr(kDmaCtrl, dma | (1u << 28));
    wr(kDmaLength, count * 4);
    wr(kSwTrigger, 1);
    int rc = -1;
    for (uint32_t waited = 0; waited < kTimeoutUs; waited += 20) {
        if (rd(kIntCtrl) & 1u) {rc = 0; break;}
        IODelay(20);
    }
    wr(kIntCtrl, (rd(kIntCtrl) & ~((1u << 24) | (1u << 28))) | 1u);
    wr(kTpgCtrl, 0);
    wr(kTpgFifoReset, 1);
    IODelay(1);
    wr(kTpgFifoReset, 0);
    wr(kTrigCtrl, (rd(kTrigCtrl) & ~((1u << 16) | 0xfu)) | 0x4u);
    wr(kScheduleCtrl2, 0);
    wr(kScheduleCtrl, 0);
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    native_panel_stats[10] = (int32_t)(ns / 1000);
    native_panel_stats[8] = native_panel_stats[8] + 1;
    if (rc) native_panel_stats[9] = native_panel_stats[9] + 1;
    return rc;
}

// DCS short write without a parameter (data type 0x05): header data0 = the command, last-command flag (bit 7).
int dcsShort(uint8_t command) {
    const uint32_t word = 0x80000000u | (0x05u << 16) | command;
    return sendPacket(&word, 1, false);
}
}  // namespace

extern "C" bool amethyst_chosen_u32(const char *name, uint32_t *value) __attribute__((weak_import));   // AmethystChosen.cpp

// The [memory rest], [display0..3], [display off], [display audit] and [memory0..3] rows (BootLog.c): speed low/mean/high.
extern "C" int amethyst_display_audit_row(unsigned index, char *row, size_t size) {
    if (index == 4 && gRest[0])
        return snprintf(row, size, "[display off] level=%u stops=%u starts=%u stuck=%u/%u failed=%x retries=%u blank=%u us=%u clocks=%x", gRest[0], gRest[1],
                        gRest[2], gRest[3], gRest[4], gRest[5], gRest[6], gRest[7], gRest[8], gRest[9]);
    if (index == 5) return snprintf(row, size, "[display audit] state=%d step=%u turns=%u", gAuditState, gAuditStep, gAuditTurns);
    if (index >= 6 && index < 10) {
        const struct amethyst_memory *m = &gMemory[index - 6];
        if (!__atomic_load_n(&m->taken, __ATOMIC_ACQUIRE)) return 0;
        return snprintf(row, size, "[memory%u] off=%u s=%u mhz=%u/%u/%u n=%u aosd=%u cxsd=%u ddr=%u modes=%u lpm=%u/%u/%u/%u", index - 6, m->screen_off, m->seconds,
                        m->low, m->mean, m->high, m->reads, m->aosd, m->cxsd, m->ddr, m->modes, m->lpm[0], m->lpm[1], m->lpm[2], m->lpm[3]);
    }
    if (index == 10 && (gMemVote[0] || gMemVote[4]))
        return snprintf(row, size, "[memory rest] on=%u low=%u awake=%u failed=%u err=%d us=%u again=%u cmd=%x/%x at=%x", gMemVote[0], gMemVote[1], gMemVote[2],
                        gMemVote[3], int32_t(gMemVote[4]), gMemVote[5], gMemVote[8], gMemVote[6], gMemVote[7], gMemAddress);
    if (index == 11 || index == 12) {
        // voter=lines it blocked/its highest value; voters as sys_pm_vx.c drv_names_volcano (unnamed ones by number).
        static const char *const names[AMETHYST_SLEEP_VOTERS] = {"tz", "l3", "hlos", "hyp", "4", "audio", "aop", "debug", "gpu", "display", "cdsp", "tme_hw", "tme_sw",
            "mdm_sw", "mdm_hw", "15", "wlan_rf", "wlan_bb", "18", "19", "20", "21", "22", "wpss", "ddr_aux", "arc_cprf"};
        const struct amethyst_sleep_report *r = &gSleepReport[index - 11];
        if (!__atomic_load_n(&r->taken, __ATOMIC_ACQUIRE)) return 0;
        int n = snprintf(row, size, "[sleep block%u] s=%u ask=%d/%d head=%x lines=%u clear=%u", index - 11, r->seconds, gSleepAsk[0], gSleepAsk[1], r->head, r->lines, r->clear);
        for (unsigned v = 0; v < AMETHYST_SLEEP_VOTERS && n > 0 && size_t(n) + 24 < size; ++v)
            if (r->blocked[v]) n += snprintf(row + n, size - n, " %s=%u/%u", names[v], r->blocked[v], r->most[v]);
        return n;
    }
    if (index == 13) {
        const struct amethyst_disp_votes *d = &gDispVotes;
        if (!__atomic_load_n(&d->taken, __ATOMIC_ACQUIRE)) return 0;
        int n = snprintf(row, size, "[display votes] clk=%x id=%x slots=%x n=%u", d->clock, d->id, d->slots, d->count);
        for (unsigned i = 0; i < d->count && n > 0 && size_t(n) + 20 < size; ++i) n += snprintf(row + n, size - n, " %x=%x", d->address[i], d->data[i]);
        return n;
    }
    if (index == 14) {
        // Did the audio DSP and the Wi-Fi processor sleep: times entered/seconds asleep since boot, ! while asleep now, - without a counter.
        static const struct {uint16_t host, item; const char *name;} parts[] = {{2, 606, "adsp"}, {2, 613, "island"}, {13, 605, "wpss"}};
        int n = snprintf(row, size, "[rest] audio=%d now=%d wakes=%d ms=%d/%d mic=%d failed=%d release=%x wifi=%d/%d/%d", &amethyst_audio_rest ? amethyst_audio_rest[1] : -1,
                         REST_AUDIO(7), REST_AUDIO(2), REST_AUDIO(4), REST_AUDIO(5), REST_AUDIO(3), REST_AUDIO(6), REST_AUDIO(0), REST_WIFI(0), REST_WIFI(1), REST_WIFI(2));
        if (n > 0 && size_t(n) + 64 < size && &amethyst_rest_stats)
            n += snprintf(row + n, size - n, " loop=%u/%u/%u", amethyst_rest_stats[0], amethyst_rest_stats[1], amethyst_rest_stats[2]);
        if (n > 0 && size_t(n) + 90 < size && &nw_wifi_doze_result && &lx_mmio_refused)
            n += snprintf(row + n, size - n, " doze=%d/%d/%ds why=%d bad=%d/%d ms=%d/%d stop=%u", nw_wifi_doze_result[0], nw_wifi_doze_result[1], nw_wifi_doze_result[5],
                          nw_wifi_doze_result[4], nw_wifi_doze_result[3], nw_wifi_doze_result[2], nw_wifi_doze_result[6], nw_wifi_doze_result[7], lx_mmio_refused);
        if (n > 0 && size_t(n) + 64 < size && &native_gpu_off_rest)
            n += snprintf(row + n, size - n, " gpu=%u/%u/%u/%u", native_gpu_off_rest[0], native_gpu_off_rest[1], native_gpu_off_rest[2], native_gpu_off_rest[3]);
        if (n > 0 && size_t(n) + 80 < size && &amethyst_touch_rest)
            n += snprintf(row + n, size - n, " touch=%u/%u/%u/%u/%u/%ums", amethyst_touch_rest[0], amethyst_touch_rest[1], amethyst_touch_rest[2],
                          amethyst_touch_rest[3], amethyst_touch_rest[4], amethyst_touch_rest[5]);
        const QcomSmem *smem = amethyst_shared_smem ? amethyst_shared_smem() : nullptr;
        for (const auto &p : parts) {
            struct amethyst_subsystem_sleep s;
            if (n <= 0 || size_t(n) + 48 >= size) break;
            if (!smem || !amethyst_subsystem_sleep_read(smem, p.host, p.item, mach_absolute_time(), &s)) n += snprintf(row + n, size - n, " %s=-", p.name);
            else n += snprintf(row + n, size - n, " %s=%u/%u%s", p.name, s.count, s.seconds, s.asleep ? "!" : "");
        }
        return n;
    }
    if (index >= 4) return 0;
    const int32_t state = __atomic_load_n(&gAuditState, __ATOMIC_ACQUIRE);
    if (state < 0) return index ? 0 : snprintf(row, size, "[display] failed %d", state);
    const struct amethyst_audit *a = &gAudits[index];
    const uint32_t taken = __atomic_load_n(&a->taken, __ATOMIC_ACQUIRE);
    if (!taken) return 0;
    return snprintf(row, size, "[display%u] ok=%u off=%u s=%u run=%x en=%x gdsc=%x/%x rcg=%x pll=%x fps=%u timing=%x status=%x dsi=%x/%x/%x", index, taken,
                    a->screen_off, a->seconds, a->running, a->enabled, a->gdsc, a->gdsc2, a->mdp_rcg, a->pll_mode, gAuditFps[index], a->timing,
                    a->status, a->dsi_ctrl, a->dsi_clk, a->dsi_clkst);
}

// The panel's brightness, 0..4095 (values 1..7 become the panel's minimum 8): DCS long write (0x39) 51 hi lo, high speed.
extern "C" int amethyst_panel_level(uint32_t level) {
    if (!gDsi) return -1;
    if (level > kMaxLevel) level = kMaxLevel;
    if (level && level < kMinLevel) level = kMinLevel;
    const uint32_t words[2] = {0xc0000000u | (0x39u << 16) | 3u, 0x51u | ((level >> 8) & 0xffu) << 8 | (level & 0xffu) << 16 | 0xffu << 24};
    IOLockLock(gLock);
    if (gPaused) {IOLockUnlock(gLock); return -1;}     // the DSI host is off; the level comes again after the panel is on
    const int rc = sendPacket(words, 2, false);
    IOLockUnlock(gLock);
    if (!rc) native_panel_stats[11] = (int32_t)level;
    return rc;
}

// Display off (28) and sleep in (10, then 120 ms), or sleep out (11, then 120 ms) and display on (29, then 10 ms). The waits
// sleep the calling thread, so this runs on a thread or work loop, never in an interrupt.
extern "C" void amethyst_sensors_screen(void) __attribute__((weak_import));   // sensors/AmethystSensors.cpp
extern "C" int amethyst_panel_power(bool on) {
    if (!gDsi) return -1;
    IOLockLock(gLock);
    // On: cleared before the panel wakes, so no core starts a power-down while the first picture is drawn.
    if (on) {
        __atomic_store_n(&native_legacy_panel_off, 0u, __ATOMIC_RELEASE);
        if (&amethyst_rest_wake) amethyst_rest_wake();
        const uint64_t since = __atomic_exchange_n(&amethyst_screen_off_since, 0ull, __ATOMIC_ACQ_REL);
        if (since) __atomic_fetch_add(&amethyst_screen_off_total, mach_absolute_time() - since, __ATOMIC_RELAXED);
        memoryWake();
        displayWake();
    }
    int rc = dcsShort(on ? 0x11 : 0x28);
    if (on) IOSleep(120);
    rc |= dcsShort(on ? 0x29 : 0x10);
    IOSleep(on ? 10 : 120);
    // Off: only when the panel took both commands.
    if (!on && !rc) {
        if (!amethyst_screen_off_since) {
            __atomic_store_n(&amethyst_screen_off_since, mach_absolute_time(), __ATOMIC_RELEASE);
            __atomic_fetch_add(&amethyst_screen_offs, 1u, __ATOMIC_RELAXED);
        }
        __atomic_store_n(&native_legacy_panel_off, 1u, __ATOMIC_RELEASE);
        displayRest();
        memoryRest();
    }
    IOLockUnlock(gLock);
    if (&amethyst_sensors_screen) amethyst_sensors_screen();
    if (!rc) native_panel_stats[12] = on ? 1 : 0;
    return rc;
}

extern kmod_info_t g_kernel_kmod_info;
extern "C" void amethyst_backlight_static_init(void) __asm__("__GLOBAL__sub_I_AmethystBacklight.cpp");
extern "C" bool amethyst_backlight_start(void);

namespace {
volatile uint32_t *gAudit[3];

uint32_t auditRead(void *, uint32_t block, uint32_t offset) {return gAudit[block][offset / 4];}

volatile uint32_t *gMemoryClock, *gSleepStats, *gSleepTable, *gDispRsc;

uint32_t sleepStat(void *, uint32_t offset) {return gSleepStats[offset / 4];}

uint32_t sleepWord(void *, uint32_t offset) {return gSleepTable[offset / 4];}
uint32_t dispWord(void *, uint32_t offset) {return gDispRsc[offset / 4];}
void takeDisplayVotes() {
    if (!gDispRsc) return;
    const uint32_t clock = gClocks[AMETHYST_DISP_RSC_CLOCK / 4];
    const QcomRscLayout l = qcom_rsc_layout(clock >> 31 || !(clock & 1) ? 0 : gDispRsc[0]);
    amethyst_disp_votes_take(&gDispVotes, clock, dispWord, nullptr, l.tcs_stride, l.cmd_stride, l.cmd_enable, l.cmd_addr, l.cmd_data);
    __atomic_store_n(&gDispVotes.taken, 1u, __ATOMIC_RELEASE);
}
// What the power controller wrote since the first message (a line every 5 s).
void takeSleepReport(unsigned slot, uint32_t seconds) {
    if (!gSleepTable || gSleepAsk[0]) return;
    struct amethyst_sleep_report r = {};
    amethyst_sleep_report_take(&r, sleepWord, nullptr);
    r.seconds = seconds;
    gSleepReport[slot] = r;
    __atomic_store_n(&gSleepReport[slot].taken, 1u, __ATOMIC_RELEASE);
}

// Four times per boot, then the thread ends. Reads only, but for the two messages that start and stop the power controller's report.
void displayAudit() {
    gAuditStep = 1;
    gAudit[0] = gClocks;
    gAudit[1] = mapRegisters(0xae36000, 0x1000);
    gAudit[2] = gDsi;
    gMemoryClock = mapRegisters(0x240ba000, 0x1000);
    gSleepStats = mapRegisters(0xc3f0000, 0x400);
    gSleepTable = mapRegisters(AMETHYST_SLEEP_REPORT, AMETHYST_SLEEP_REPORT_BYTES);
    gDispRsc = mapRegisters(AMETHYST_DISP_RSC, AMETHYST_DISP_RSC_BYTES);
    gSleepAsk[0] = gSleepAsk[1] = 1;
    if (!gAudit[0] || !gAudit[1]) {__atomic_store_n(&gAuditState, -12, __ATOMIC_RELEASE); return;}
    __atomic_store_n(&gAuditState, 1, __ATOMIC_RELEASE);
    static const struct {bool off; uint32_t seconds;} when[4] = {{false, 5}, {true, 10}, {true, 60}, {false, 5}};
    uint32_t same = 0;
    bool last = false;
    for (unsigned slot = 0; slot < 4;) {
        gAuditStep = 2;
        IOSleep(1000);
        gAuditTurns = gAuditTurns + 1;
        const bool off = __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE);
        same = off == last ? same + 1 : 0;
        last = off;
        // 5 s into the first long screen off: ask for the report, so its lines are of a phone at rest.
        if (slot == 1 && off && same == 5 && gSleepAsk[0] == 1 && amethyst_shared_aoss) gSleepAsk[0] = amethyst_shared_aoss(AMETHYST_SLEEP_ASK);
        if (off != when[slot].off || same < when[slot].seconds) continue;
        struct amethyst_audit a = {};
        gAuditStep = 3;
        amethyst_audit_take(&a, auditRead, nullptr);
        gAuditStep = 4;
        if (a.taken == 2) {
            const uint64_t began = mach_absolute_time();
            IOSleep(1000);
            const uint32_t frames = auditRead(nullptr, 1, AMETHYST_AUDIT_FRAMES) - a.frames;
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
            gAuditFps[slot] = ns ? uint32_t(uint64_t(frames) * 1000000000ull / ns) : 0;
        }
        if (gMemoryClock && gSleepStats) {
            struct amethyst_memory m = {};
            uint32_t sum = 0;
            for (unsigned i = 0; i < 50; ++i) {amethyst_memory_speed(&m, gMemoryClock[AMETHYST_MEMORY_PERIOD / 4], &sum); IOSleep(20);}
            amethyst_memory_counts(&m, sleepStat, nullptr);
            m.screen_off = off; m.seconds = same;
            gMemory[slot] = m;
            __atomic_store_n(&gMemory[slot].taken, 1u, __ATOMIC_RELEASE);
        }
        if (!slot) takeDisplayVotes();
        if (slot == 1 || slot == 2) takeSleepReport(slot - 1, same);
        if (slot == 2 && !gSleepAsk[0]) gSleepAsk[1] = amethyst_shared_aoss(AMETHYST_SLEEP_STOP);
        a.screen_off = off;
        a.seconds = same;
        const uint32_t taken = a.taken;
        a.taken = 0;
        gAudits[slot] = a;
        __atomic_store_n(&gAudits[slot].taken, taken, __ATOMIC_RELEASE);
        ++slot;
    }
    __atomic_store_n(&gAuditState, 2, __ATOMIC_RELEASE);
}

unsigned gMode;
uint32_t gLevel = 2048;

void panelThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "amethyst-panel");
    if (gMode == 2) {
        amethyst_panel_level(kMaxLevel);
        IOSleep(2000);
        amethyst_panel_level(200);
        IOSleep(2000);
        amethyst_panel_level(gLevel);
        native_panel_stats[0] = 2;
    } else if (gMode == 4) {
        amethyst_panel_power(false);
        IOSleep(3000);
        amethyst_panel_power(true);
        amethyst_panel_level(kMaxLevel);
        native_panel_stats[0] = 2;
    } else if (gMode == 3) {
        // The service class registers with the kernel's module here (its static initializer is out of __mod_init_func), as sheng's
        // BacklightProbe.cpp does.
        if (!OSKextRegisterBoardClasses) {fail(5, -78); return;}
        const OSReturn status = OSKextRegisterBoardClasses(g_kernel_kmod_info.name, amethyst_backlight_static_init);
        if (status) {fail(5, status == kOSKextReturnNoMemory ? -12 : status); return;}
        if (!amethyst_backlight_start()) {fail(6, -19); return;}
        native_panel_stats[0] = 3;
        displayAudit();
    }
}
}  // namespace

extern "C" void amethyst_panel_probe(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("amethyst-panel", &mode, sizeof mode) || !mode || mode > 4 || native_panel_stats[0]) return;
    PE_parse_boot_argn("amethyst-panel-level", &gLevel, sizeof gLevel);
    if (gLevel > kMaxLevel) gLevel = kMaxLevel;
    gLock = IOLockAlloc();
    IODeviceMemory *memory = IODeviceMemory::withRange(kDsi0, kDsiBytes);
    gMap = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    gDsi = gMap ? reinterpret_cast<volatile uint32_t *>(gMap->getVirtualAddress()) : nullptr;
    if (!gLock || !gDsi) {gDsi = nullptr; fail(1, -12); return;}
    snapshot();
    gClocks = mapRegisters(0xaf00000, 0x12000);
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        OSData *data = OSDynamicCast(OSData, chosen->getProperty("amethyst-display-off"));
        uint32_t level = 0;
        if (data && data->getLength() == sizeof level) memcpy(&level, data->getBytesNoCopy(), sizeof level);
        chosen->release();
        gRest[0] = level <= 2 ? level : 0;
    }
    uint32_t memoryOff = 0;
    if (amethyst_chosen_u32 && amethyst_chosen_u32("amethyst-memory-off", &memoryOff) && memoryOff == 1) memoryPrepare();
    native_panel_stats[12] = 1;
    native_panel_stats[0] = 1;
    if (mode == 1) return;
    gMode = mode;
    thread_t thread = nullptr;
    if (kernel_thread_start(panelThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else fail(4, -12);
}
