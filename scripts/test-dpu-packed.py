#!/usr/bin/env python3
"""Host test of the compressed screen's bookkeeping (off by default on the phone): the display driver's slots, cut out of the pinned source with
patches/gop-framebuffer applied, against the real links of package/AmethystDpuScanout.h. Every reference and every wiring must come out even.

usage: test-dpu-packed.py <pinned GopFramebuffer directory>"""
from pathlib import Path
import shutil, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
HARNESS = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>
#define OSSafeReleaseNULL(p) do{if(p)(p)->release();(p)=nullptr;}while(0)
typedef uint64_t IOByteCount,addr64_t; typedef int IOReturn; struct IOLock {int held=0;};
enum{kIOReturnSuccess=0,kIOReturnUnsupported=-1,kIOReturnBadArgument=-2,kIOReturnNotFound=-3,kIOReturnNoSpace=-4,kIOMemoryMapperNone=0};
static void IOLockLock(IOLock *l){assert(!l->held);l->held=1;} static void IOLockUnlock(IOLock *l){assert(l->held);l->held=0;}
struct Base {int refs=1;void retain(){++refs;}void release(){assert(refs>0);--refs;}};
struct OSObject:Base {}; struct IOMemoryDescriptor:Base {
    uint64_t pa,size;int wired=0;bool broken=false,odd=false;IOMemoryDescriptor(uint64_t p,uint64_t n):pa(p),size(n){}
    uint64_t getLength(){return size;} int prepare(){assert(refs>0);if(broken)return -9;++wired;return 0;} void complete(){assert(wired>0 && refs>0);--wired;}
    uint64_t getPhysicalSegment(uint64_t at,uint64_t *n,int){assert(wired>0);*n=size-at<65536?size-at:65536;return pa+at+(odd?1:0);}
};
#include "AmethystDpuCore.h"
extern "C" {volatile uint32_t native_board_packed[16];}
static uint64_t mapped[4];static bool mapFails=false;
namespace amethyst_scan {
struct {bool packedReady=true;} gCore; static uint32_t gOn=8; constexpr uint32_t ModeFlip=8;
@GLOBALS@
}
extern "C" {
@LINKS@
uint32_t native_board_scan_map(unsigned slot,const uint64_t *pages,unsigned count){assert(count);if(mapFails)return 0;mapped[slot]=pages[0];assert(pages[count-1]==pages[0]+(count-1)*4096ull);return 0x10000000+slot*0x2000000;}
uint32_t native_ufs_dpu_map(unsigned,const uint64_t *,unsigned){return 0;}
}
static uint32_t native_legacy_direct[14];static unsigned failed;
struct Display {
@STRUCT@
    static constexpr unsigned kDirectSlots=4; DirectSlot directSlots[kDirectSlots]={};
    uint64_t directClock=0;int shownSlot=-1,pendingSlot=-1;uint32_t boardMode=8;unsigned boardMaps=0;uint64_t pages[8192],*directPages=pages;
    void boardFail(unsigned why){failed=why;}
@METHODS@
};
int main(){
    using namespace amethyst_scan;
    static Display d; static IOLock lock; gLinkLock=&lock; gWidth=1220; gHeight=2712;
    const uint64_t kLinear=13885440+4096-13885440%4096,kPacked=14680064; const uint32_t layout[4]={0x18000,5120,128,14000000};
    std::vector<OSObject> s(6); std::vector<IOMemoryDescriptor> m,c;
    for(int i=0;i<6;++i){m.emplace_back(0x900000000ull+i*0x4000000ull,kLinear);c.emplace_back(0xa00000000ull+i*0x4000000ull,kPacked);}
    assert(amethyst_scan_link(m[0].pa,nullptr,0,nullptr)==kIOReturnNotFound);
    // Slots are handed out from the last one: surface 0 lives in 3, 1 in 2, 2 in 1.
    for(int i=0;i<3;++i){const int k=d.directSlot(&s[i],&m[i]);assert(k==3-i && mapped[k]==m[i].pa && !d.directSlots[k].packed);d.shownSlot=k;}
    for(int i=0;i<3;++i)assert(amethyst_scan_link(m[i].pa,nullptr,0,nullptr)==kIOReturnSuccess);
    uint32_t bad[4];
    for(int f=0;f<6;++f){memcpy(bad,layout,16);if(f==0)bad[0]=0x18001;if(f==1)bad[1]=4864;if(f==2)bad[2]=0;if(f==3)bad[3]=uint32_t(kPacked)+1;if(f==4)bad[3]=13000000;if(f==5)bad[0]=0x1000;
        if(f==1)bad[1]=1220*4-256;assert(amethyst_scan_link(m[0].pa,&c[0],kPacked,bad)==kIOReturnBadArgument && c[0].refs==1);}
    // Linked while its surface is on screen (surface 2): the slot changes when it is off it.
    for(int i=0;i<3;++i)assert(!amethyst_scan_link(m[i].pa,&c[i],kPacked,layout));
    assert(d.directSlot(&s[2],&m[2])==1 && mapped[1]==m[2].pa);
    assert(d.directSlot(&s[0],&m[0])==3 && mapped[3]==c[0].pa && d.directSlots[3].packed==&c[0] && d.directSlots[3].layout[1]==5120 && c[0].wired==1);
    d.shownSlot=3; assert(d.directSlot(&s[2],&m[2])==1 && mapped[1]==c[2].pa);
    assert(d.directSlot(&s[0],&m[0])==3 && c[0].refs==3 && c[0].wired==1);          // link, slot, ours; nothing changes
    // Another companion for the same surface.
    assert(!amethyst_scan_link(m[2].pa,&c[3],kPacked,layout) && c[2].refs==2); assert(d.directSlot(&s[2],&m[2])==1 && mapped[1]==c[3].pa && c[2].refs==1 && !c[2].wired);
    // The driver frees one that is on screen: it stays readable until the slot moves on, then the surface itself is shown again.
    amethyst_scan_unlink(&c[0]); assert(c[0].refs==2 && c[0].wired==1); d.shownSlot=1;
    assert(d.directSlot(&s[0],&m[0])==3 && mapped[3]==m[0].pa && c[0].refs==1 && !c[0].wired && !d.directSlots[3].packed);
    // Eviction gives everything back; a new slot for a linked surface shows the companion at once.
    d.shownSlot=3; assert(!amethyst_scan_link(m[4].pa,&c[4],kPacked,layout)); int k=d.directSlot(&s[4],&m[4]); assert(k==0 && mapped[0]==c[4].pa && m[4].wired==1);
    d.pendingSlot=1; k=d.directSlot(&s[5],&m[5]); assert(k==2 && m[1].refs==1 && !m[1].wired && s[1].refs==1);
    d.pendingSlot=-1;
    // Failures: a companion that cannot be wired, one with odd pages, a display that does not take the pages.
    c[5].broken=true; assert(!amethyst_scan_link(m[5].pa,&c[5],kPacked,layout)); assert(d.directSlot(&s[5],&m[5])==-1 && c[5].refs==2 && mapped[2]==m[5].pa);
    c[5].broken=false;c[5].odd=true; assert(d.directSlot(&s[5],&m[5])==-1 && c[5].refs==2 && !c[5].wired && m[5].refs==1 && !m[5].wired && !d.directSlots[2].surface);
    c[5].odd=false; mapFails=true; assert(d.directSlot(&s[5],&m[5])==-1 && m[5].refs==1 && !m[5].wired); mapFails=false;
    assert(d.directSlot(&s[5],&m[5])==2 && mapped[2]==c[5].pa);
    assert(amethyst_scan_link(m[1].pa,nullptr,0,nullptr)==kIOReturnNotFound && amethyst_scan_link(m[5].pa,nullptr,0,nullptr)==kIOReturnSuccess);
    d.shownSlot=-1; for(auto &x:c)amethyst_scan_unlink(&x);
    for(auto &slot:d.directSlots)if(slot.surface)d.dropSlot(slot);
    for(int i=0;i<6;++i)assert(s[i].refs==1 && m[i].refs==1 && !m[i].wired && c[i].refs==1 && !c[i].wired);
    std::vector<IOMemoryDescriptor> many; for(int i=0;i<17;++i)many.emplace_back(0xb00000000ull+i*0x4000000ull,kPacked);
    for(int i=0;i<17;++i)assert(amethyst_scan_link(many[i].pa,&many[i],kPacked,layout)==(i<16?kIOReturnSuccess:kIOReturnNoSpace));
    gCore.packedReady=false; assert(amethyst_scan_link(m[0].pa,nullptr,0,nullptr)==kIOReturnUnsupported);
    puts("packed: all references even");
}
"""
def cut(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]
pinned = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as t:
    work = Path(t)
    shutil.copy(pinned / 'NativeLegacyDisplay.cpp', work); shutil.copy(pinned / 'NativeGOPPresenter.cpp', work)
    for fix in sorted((ROOT / 'patches/gop-framebuffer').glob('*.patch')):
        subprocess.run(['patch', '-p1', '-s', '-i', fix], cwd=work, check=True)
    src, scan = (work / 'NativeLegacyDisplay.cpp').read_text(), (ROOT / 'package/AmethystDpuScanout.h').read_text()
    out = HARNESS.replace('@GLOBALS@', cut(scan, 'struct Link {', 'static void (*volatile gVsyncTo)'))
    out = out.replace('@LINKS@', cut(scan, 'void native_board_scan_slot(', '// native_board_packed: [0]'))
    out = out.replace('@STRUCT@', cut(src, '    struct DirectSlot {', '    static constexpr unsigned kDirectSlots'))
    out = out.replace('@METHODS@', cut(src, '    unsigned gatherPages(', '    // A provider\'s failed query'))
    (work / 't.cpp').write_text(out)
    subprocess.run(['clang++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-Wno-unused', '-Wno-tautological-pointer-compare', '-Wno-pointer-bool-conversion', '-Wno-parentheses',
                    '-Wno-logical-op-parentheses', '-Wno-bitwise-op-parentheses', '-Wno-missing-field-initializers', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-g', '-I', ROOT / 'package', '-o', work / 't', work / 't.cpp'], check=True)
    subprocess.run([work / 't'], check=True)
