// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "AmethystButtons.h"
#include "AmethystSpmiRead.h"
#include "AmethystButtonsRetry.h"
#include "../AmethystRest.h"
extern "C" void snapshotLog(const char *,...);
namespace {
uintptr_t observer;
void (*sink)(void *,uint32_t);
void *sinkContext;
IOLock *sinkLock;
uint8_t current;
}
// BootLog's [buttons] row: [0] state (1 polling, 2 no channel, 3 no map), [1] reads, [2] reports, [3] failed reads, [4] longest run of failed
// reads, [5] last failure (-rc << 16 | status low half), [6] ms of the last report, [7] keys now, [8] real length of the last press in ms,
// [9] the shortest, [10] presses made longer for iOS.
extern "C" {volatile uint32_t amethyst_buttons_stats[12];}
namespace {
uint32_t rd(void *p,unsigned o) {
    uint32_t v;uintptr_t a=reinterpret_cast<uintptr_t>(p)+o;
    __asm__ volatile("ldr %w0, [%1]":"=r"(v):"r"(a):"memory");return v;
}
void wr(void *p,unsigned o,uint32_t v) {
    uintptr_t a=reinterpret_cast<uintptr_t>(p)+o;
    __asm__ volatile("str %w0, [%1]\n\tdsb sy"::"r"(v),"r"(a):"memory");
}
void delay(void *){IODelay(1);}
IOMemoryMap *map(uint64_t pa,unsigned size,IOOptionBits flags) {
    auto *m=IODeviceMemory::withRange(pa,size);if(!m)return nullptr;
    auto *v=m->map(flags);m->release();return v;
}
int find(uintptr_t base,unsigned count,unsigned ppid) {
    int result=-1;
    for(unsigned i=0;i<count;++i) {
        uint32_t m=rd(reinterpret_cast<void *>(base),0x2000+4*i);
        if(m && ((m>>8)&4095)==ppid) {if(result>=0)return -1;result=i;}
    }
    return result;
}
void worker(void *,wait_result_t) {
    auto *core=map(0xc400000,0x3000,kIOMapReadOnly|kIOMapInhibitCache);
    auto *obs=map(0xc440000,0x8000,kIOMapInhibitCache);
    if(!core || !obs || !core->getVirtualAddress() || !obs->getVirtualAddress()) {
        snapshotLog("AmethystButtons: polling map failed\n");amethyst_buttons_stats[0]=3;
        if(core)core->release();if(obs)obs->release();thread_terminate(current_thread());return;
    }
    uintptr_t base=core->getVirtualAddress();observer=obs->getVirtualAddress();
    unsigned version=rd(reinterpret_cast<void *>(base),0),count=rd(reinterpret_cast<void *>(base),4)&2047;
    int pon=-1,gpio=-1;
    if(version>=0x70000000 && version<0x80000000 && count && count<=1024) {
        pon=find(base,count,0x013);
        // Amethyst DTS c7bccfee: pmxr2230.dtsi reg=<1 SPMI_USID>,
        // volcano-pmic-overlay.dtsi GPIO6 active-low: PID0x88+5.
        gpio=find(base,count,0x18d);
    }
    core->release();
    snapshotLog("AmethystButtons: polling pon=%d gpio=%d version=%08x\n",pon,gpio,version);
    if(pon>=0) {
        AmethystButtonsFilter filter={};AmethystButtonsHold hold={};unsigned errors=0,streak=0;
        amethyst_buttons_stats[0]=1;
        for(;;) {
            uint8_t p=0,g=1,report=0;uint32_t status=0;
            int rc=amethyst_spmi_read8(reinterpret_cast<void *>(observer),rd,wr,delay,pon,16,&p,&status);
            if(!rc && gpio>=0)rc=amethyst_spmi_read8(reinterpret_cast<void *>(observer),rd,wr,delay,gpio,16,&g,&status);
            uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
            amethyst_buttons_step(&filter,!rc,amethyst_buttons_mask(p,g),&report);
            const bool changed=amethyst_buttons_hold(&hold,!rc,report,ns/1000000,&report);
            amethyst_buttons_stats[8]=hold.last_ms;amethyst_buttons_stats[9]=hold.least_ms;amethyst_buttons_stats[10]=hold.stretched;
            if(changed) {
                if(&amethyst_rest_wake)amethyst_rest_wake();
                IOLockLock(sinkLock);current=report;if(sink)sink(sinkContext,current);IOLockUnlock(sinkLock);
                amethyst_buttons_stats[2]=amethyst_buttons_stats[2]+1;amethyst_buttons_stats[6]=(uint32_t)(ns/1000000);amethyst_buttons_stats[7]=report;
                snapshotLog("AmethystButtons: report=%02x pon=%02x gpio=%02x rc=%d\n",report,p,g,rc);
            }
            if(rc && ++errors==1)snapshotLog("AmethystButtons: polling read rc=%d status=%08x; released keys\n",rc,status);
            // A failed read (one timeout is enough when the bus is busy) used to end this thread, and with it every button until the next
            // boot. The filter has released the keys; try again, more and more slowly while it keeps failing.
            amethyst_buttons_stats[1]=amethyst_buttons_stats[1]+1;
            streak=rc?streak+1:0;
            if(rc) {
                amethyst_buttons_stats[3]=amethyst_buttons_stats[3]+1;
                if(streak>amethyst_buttons_stats[4])amethyst_buttons_stats[4]=streak;
                amethyst_buttons_stats[5]=(uint32_t)(-rc)<<16 | (status&0xffff);
            }
            // Nothing pressed or half-way through a press, and the screen off: once per beat (AmethystRest.h).
            const bool still=!rc && !changed && !report && !filter.previous && !filter.stable;
            if(still && &amethyst_rest_sleep)amethyst_rest_sleep(10,AMETHYST_REST_BUTTONS);
            else IOSleep(amethyst_buttons_wait_ms(streak));
        }
    }
    amethyst_buttons_stats[0]=2;
    obs->release();thread_terminate(current_thread());
}
}
extern "C" void native_buttons_set_sink(void (*callback)(void *,uint32_t),void *context);
extern "C" void native_buttons_set_sink(void (*callback)(void *,uint32_t),void *context) {
    // Called serially by the HID service lifecycle; worker starts only here.
    if(!sinkLock)sinkLock=IOLockAlloc();
    if(!sinkLock)return;
    IOLockLock(sinkLock);sink=callback;sinkContext=context;
    if(sink)sink(sinkContext,current);IOLockUnlock(sinkLock);
    static bool started=false;unsigned enabled=1;PE_parse_boot_argn("amethyst-buttons",&enabled,sizeof enabled); // on by default
    if(callback && enabled==1 &&
        !__atomic_exchange_n(&started,true,__ATOMIC_ACQ_REL)) {
        thread_t thread=THREAD_NULL;
        kern_return_t rc=kernel_thread_start(worker,nullptr,&thread);
        if(rc==KERN_SUCCESS)thread_deallocate(thread);
        snapshotLog("AmethystButtons: polling thread rc=%d\n",rc);
    }
}
