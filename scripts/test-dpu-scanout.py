#!/usr/bin/env python3
"""Host test of the direct scanout and hardware vsync code (off by default on the phone).

usage: test-dpu-scanout.py <pinned GopFramebuffer directory>
1. AmethystDpuCore.h against fake registers (test-dpu-scanout.cpp).
2. The display driver's own methods, cut out of the pinned source with patches/gop-framebuffer applied, with a fake board and swap queue.
Nothing here says it works on the phone."""
from pathlib import Path
import shutil, subprocess, sys, tempfile

ROOT = Path(__file__).resolve().parents[1]
CXX = ['clang++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-Wno-logical-op-parentheses', '-Wno-bitwise-op-parentheses', '-Wno-parentheses',
       '-fsanitize=address,undefined', '-fno-sanitize-recover=all']

HARNESS = r"""
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
struct OriginalLegacySwapRequest {int id;};
struct OSObject {}; struct IOMemoryDescriptor {};
struct IOTimerEventSource {uint64_t due=0;void setTimeoutUS(unsigned us);void setTimeoutMS(unsigned ms){setTimeoutUS(ms*1000);}void wakeAtTime(uint64_t t){due=t;}void cancelTimeout(){due=0;}};
static uint64_t now=1;   // microseconds
void IOTimerEventSource::setTimeoutUS(unsigned us){due=now+us;}
static uint64_t mach_absolute_time(){return now;} static uint64_t mach_continuous_time(){return now;}
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns){*ns=t*1000;}
static void PE_parse_boot_argn(const char *,unsigned *,unsigned long){}
template<class...A> static void gpuTraceEvent(A...){}
enum{GpuTraceDisplayFence,GpuTraceDisplayLatch}; constexpr int kIOReturnIOError=-5,kIOReturnSuccess=0; constexpr unsigned NGP_BGRX8888=0;
static uint32_t native_legacy_direct[14],native_legacy_early_retires,native_legacy_early_failures,boardFlips,vsyncsSent;
static void native_legacy_vsync_observed(unsigned,unsigned){} static void native_legacy_vsync_notify(void *,uint64_t,uint64_t,uint64_t){++vsyncsSent;}
static void native_legacy_transfer_observed(int,const void *,uint64_t){} static void native_legacy_gpu_fallback_observed(int){}
static uint32_t native_display_stamp[3];static unsigned stages[3];static void native_legacy_swap_stage(unsigned stage){++stages[stage];}
// The board and the GPU, as the tests set them.
static int pollState=1;static bool settles=true,offers=true,fencesKnown=true;static unsigned shown,failedWhy;static uint32_t fSubmitted,fRetired,vIrq;static bool vOn,vLost;
static std::vector<int> order;   // 1xx plane shows xx, 2 retired, 3 offered, 4 CPU copy
extern "C" {
bool native_board_scan_flip(unsigned where,uint32_t,uint32_t){++boardFlips;shown=where;order.push_back(100+int(where));return true;}
bool native_board_scan_flip_packed(uint32_t,const uint32_t *){++boardFlips;shown=2;order.push_back(102);return true;}
int native_board_scan_poll(void){return pollState;} bool native_board_scan_settle(void){return settles;}
void native_board_scan_fail(unsigned why){failedWhy=why;shown=0;order.push_back(100);}
void native_board_scan_vsync_on(bool on){vOn=on;} void native_board_scan_vsync_lost(void){vLost=true;vOn=false;}
void native_board_scan_vsync_stats(uint32_t *v,uint32_t *s){*v=vIrq;*s=0;}
__attribute__((weak)) bool native_gpu_fences(uint32_t *s,uint32_t *r){*s=fSubmitted;*r=fRetired;return fencesKnown;}
__attribute__((weak)) bool native_adreno_fences(uint32_t *,uint32_t *){return false;}
__attribute__((weak)) bool native_adreno_fences_detail(uint32_t *,uint32_t *,uint32_t *){return false;}
}
static bool native_legacy_gpu_offer(void *,IOMemoryDescriptor *,uint64_t,uint32_t,uint32_t,unsigned){if(offers)order.push_back(3);return offers;}
struct Display {
    bool transferred=false,shadowValid=false,traceGpuComplete=false,fenceCaptured=false,fenceSlow=false,gpuBypass=false,gpuRetired=false,directOn=true,directBoot=true;
    bool boardWide=false,boardSkip=false,boardVsyncUp=false,vsyncArmed=false,wanted=true;
    uint32_t boardMode=8,boardVsyncSeen=0,fenceTarget=0,shownStride=0;unsigned boardShown=0,boardFences=0,boardMaps=0,vsyncHz=120;
    uint64_t fenceSince=0,latchStart=0,gpuTraceRequest=0,gpuLength=0,boardVsyncAt=0,vsyncNext=0,vsyncInterval=8333;
    int shownSlot=-1,pendingSlot=-1;uint32_t *mdp=nullptr;static constexpr uint32_t kCtlFlush=0,kBootIova=0,kBootStride=0,kVig[2]={0,0};
    const OriginalLegacySwapRequest *fenceFor=nullptr,*latchRequest=nullptr,*gpuRequest=nullptr,*head=nullptr;
    IOTimerEventSource fence,latch,vsync,*fenceTimer=&fence,*latchTimer=&latch,*vsyncTimer=&vsync;
    struct {uint32_t iova=0x10000000;IOMemoryDescriptor *packed=nullptr;uint32_t layout[3]={};} directSlots[4];int slotAnswer=0,kicks=0;bool half=false;
    const OriginalLegacySwapRequest *validated[8]={};uint32_t stampedFence[8]={};bool stamped[8]={};
    void hand(const OriginalLegacySwapRequest *r,unsigned at){validated[at]=r;stampFence(at);}
    uint64_t traceId(const void *){return 0;} void stat(unsigned){} void note(unsigned,int,const void *){} void noteFlipDelay(const void *){}
    static unsigned halfOfferFormat(){return 1;}
    bool vsyncWanted() const {return wanted;}
    int directSlot(OSObject *,IOMemoryDescriptor *){return slotAnswer;}
    bool retireSwap(const OriginalLegacySwapRequest *r,bool){if(r!=head)return false;order.push_back(2);head=nullptr;return true;}
    void finishTransfer(const OriginalLegacySwapRequest *r,bool=false){retireSwap(r,true);transferred=false;}
    void kickSwapQueue(){++kicks;if(head && !transferred)kick();}
    void kick(){OSObject o;IOMemoryDescriptor m;present(head,&o,&m,5120,1220,2712,13885440);gpuBypass=false;}
    void present(const OriginalLegacySwapRequest *request,OSObject *surface,IOMemoryDescriptor *memory,uint64_t sourceStride,uint32_t width,uint32_t height,uint64_t length) {
@PRESENT@
        order.push_back(4);transferred=true;finishTransfer(request);
    }
@METHODS@
};
static int bad;
#define CHECK(x) do{if(!(x)){printf("  FAIL line %d: %s; order",__LINE__,#x);for(int o:order)printf(" %d",o);printf("\n");++bad;}}while(0)
static void fresh(){order.clear();pollState=1;settles=offers=fencesKnown=true;failedWhy=0;fSubmitted=fRetired=0;now+=1000;memset(native_legacy_direct,0,sizeof native_legacy_direct);memset(stages,0,sizeof stages);}
using V=std::vector<int>;
int main(){
    OriginalLegacySwapRequest a{1},b{2};
    {fresh();Display d;d.head=&a;fSubmitted=5;fRetired=4;d.kick();CHECK(order.empty() && d.transferred);   // the GPU is not done
     now+=200;fRetired=5;d.fenceTick();CHECK((order==V{102}) && d.latchRequest==&a);
     pollState=0;now+=500;d.latchTick();CHECK(d.latchRequest && order.size()==1);
     CHECK(stages[1]==1 && !stages[2]);   // flipped, not on screen yet
     pollState=1;d.latchTick();CHECK((order==V{102,2}) && !d.transferred && d.shownSlot==0 && stages[2]==1);}
    {fresh();Display d;d.head=&a;d.kick();pollState=0;now+=60000;d.latchTick();                              // never latched: the copy shows it
     CHECK((order==V{102,100,3,2}) && failedWhy==30 && !d.directOn && !d.boardMode && d.gpuRequest==&a);
     d.finishGpuSwap(0);CHECK(!d.transferred);d.head=&b;d.kick();CHECK(order.back()==2 && !failedWhy==false);}
    {fresh();Display d;d.head=&a;d.kick();pollState=-1;d.latchTick();CHECK(failedWhy==31 && !d.directOn && order[1]==100);}
    {fresh();Display d;d.head=&a;d.kick();d.latchTick();order.clear();                                       // surface on screen, next one is half float
     d.head=&b;d.half=true;d.kick();CHECK((order==V{3}) && d.head==&b);                                      // not retired early, screen unchanged
     d.finishGpuSwap(0);CHECK((order==V{3,100,2}) && d.boardShown==0);}
    {fresh();Display d;d.head=&a;d.kick();d.latchTick();order.clear();offers=false;d.head=&b;d.half=true;d.kick();CHECK((order==V{100,4,2}));}
    {fresh();Display d;d.head=&a;fencesKnown=false;d.kick();CHECK(order.empty());                            // fences unknown: 100 ms, then the copy
     for(int i=0;i<600 && order.empty();++i){now+=200;d.fenceTick();}CHECK((order==V{3,2}) && !failedWhy);d.finishGpuSwap(0);
     for(int k=0;k<7;++k){d.head=&b;d.kick();for(int i=0;i<600 && d.head;++i){now+=200;d.fenceTick();}d.finishGpuSwap(0);}CHECK(failedWhy==34 && !d.directOn);}
    {fresh();Display d;d.head=&a;fSubmitted=9;fRetired=8;d.kick();const uint64_t t=now;while(order.empty() && now-t<3000000){now+=200;d.fenceTick();}
     CHECK((order==V{3,2}) && now-t<1100000 && d.directOn);}                                                 // a slow GPU costs one copy, no more
    {fresh();Display d;d.boardMode=4;d.boardWide=true;d.directOn=false;d.head=&a;d.kick();CHECK((order==V{3,2}));
     d.finishGpuSwap(0);CHECK((order==V{3,2,101}) && !d.transferred);d.head=&b;d.kick();d.finishGpuSwap(0);CHECK((order==V{3,2,101,3,2}));
     order.clear();offers=false;d.head=&a;d.kick();CHECK((order==V{100,4,2}));                               // the CPU draws into the boot memory
     offers=true;d.head=&b;d.kick();settles=false;d.finishGpuSwap(0);CHECK(failedWhy==30 && !d.boardMode && d.boardWide);
     order.clear();d.head=&a;d.kick();CHECK((order==V{4,2}));}                                               // never offered to the hidden buffer again
    {fresh();Display d;d.boardMode=0;d.directOn=false;boardFlips=0;d.head=&a;d.kick();d.finishGpuSwap(0);offers=false;d.head=&b;d.kick();
     CHECK((order==V{3,2,4,2}) && !boardFlips);}                                                             // off: the plane is never touched
    {fresh();Display d;d.boardVsyncUp=true;vsyncsSent=0;vIrq=0;d.armVsync();CHECK(vOn && d.vsyncArmed);
     for(int i=0;i<5;++i){now+=8333;++vIrq;d.boardVsyncAt=now;d.boardVsyncTick();}CHECK(vsyncsSent==5);
     ++vIrq;now+=50000;d.vsyncTick();CHECK(d.boardVsyncUp && vsyncsSent==5);                                 // a busy work loop is no loss
     now+=50000;d.vsyncTick();CHECK(vLost && !d.boardVsyncUp && vsyncsSent==6 && d.vsyncArmed);              // no interrupts: the timer again
     now+=8333;d.vsyncTick();CHECK(vsyncsSent==7);}
    {fresh();Display d;d.boardVsyncUp=true;d.armVsync();d.wanted=false;d.boardVsyncTick();CHECK(!vOn && !d.vsyncArmed);}
    // A frame handed over while another one is shown: it waits for its own work (5), not for what an app submitted later (9).
    {fresh();memset(native_display_stamp,0,sizeof native_display_stamp);Display d;d.head=&a;d.hand(&a,0);d.kick();pollState=0;now+=500;d.latchTick();
     fSubmitted=5;d.hand(&b,1);fSubmitted=9;pollState=1;fRetired=4;d.latchTick();order.clear();d.validated[0]=nullptr;d.head=&b;d.kick();
     CHECK(order.empty() && d.fenceTarget==5);                                                               // its own work is not done: still waiting
     fRetired=5;now+=200;d.fenceTick();CHECK((order==V{102}) && native_display_stamp[0]==1 && native_display_stamp[1]==4);}
    {fresh();Display d;fencesKnown=false;d.hand(&a,0);fencesKnown=true;fSubmitted=7;fRetired=6;d.head=&a;d.kick();CHECK(order.empty() && d.fenceTarget==7);}   // no stamp: as before
    {fresh();Display d;fSubmitted=0xfffffffe;fRetired=0xfffffffd;d.hand(&a,0);fSubmitted=3;d.head=&a;d.kick();CHECK(order.empty() && d.fenceTarget==0xfffffffe);
     fRetired=0xfffffffe;d.fenceTick();CHECK((order==V{102}));}                                              // the counter wraps
    printf("driver: %d failure(s)\n",bad);return bad!=0;
}
"""

def method(text, head):
    start = text.index('    ' + head)
    depth, at = 0, text.index('{', start)
    for i in range(at, len(text)):
        depth += {'{': 1, '}': -1}.get(text[i], 0)
        if depth == 0:
            return text[start:i + 1] + '\n'

with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    subprocess.run([*CXX, '-I', ROOT / 'package', '-o', work / 'core', ROOT / 'scripts/test-dpu-scanout.cpp'], check=True)
    failed = subprocess.run([work / 'core']).returncode
    copy = work / 'src'
    pinned = Path(sys.argv[1]).resolve()
    assert (pinned / 'NativeLegacyDisplay.cpp').is_file(), 'usage: test-dpu-scanout.py <pinned GopFramebuffer>'
    shutil.copytree(pinned, copy, ignore=shutil.ignore_patterns('.git'))
    for fix in sorted((ROOT / 'patches/gop-framebuffer').glob('*.patch')):
        subprocess.run(['patch', '-p1', '--fuzz=0', '--batch', '--forward', '-i', fix], cwd=copy, check=True, stdout=subprocess.DEVNULL)
    text = (copy / 'NativeLegacyDisplay.cpp').read_text()
    names = ['void boardFail(', 'bool boardShow(', 'void boardVsyncTick(', 'void flip(uint32_t iova', 'void stampFence(', 'bool gpuWrote(', 'void fenceTick(', 'void latchTick(',
             'void directToBoot(', 'void armVsync(', 'void vsyncTick(', 'void finishGpuSwap(']
    first = text.index('        if(directOn && !half && !gpuBypass && latchRequest)stat(5);')
    last = text.index('        // Surfaces may be write-combined', first)
    code = HARNESS.replace('@PRESENT@', text[first:last]).replace('@METHODS@', ''.join(method(text, name) for name in names))
    code = code.replace('__asm__ volatile("dsb sy" ::: "memory");', '')
    (work / 'driver.cpp').write_text(code)
    subprocess.run([*CXX, '-Wno-unused', '-Wno-unused-parameter', '-Wno-tautological-pointer-compare', '-Wno-pointer-bool-conversion',
                    '-o', work / 'driver', work / 'driver.cpp'], check=True)
    failed |= subprocess.run([work / 'driver']).returncode
if failed:
    raise SystemExit('FAIL')
print('PASS: scanout and vsync logic, with its failure paths, on fake registers')
