// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only look at the amethyst (SM7635 "volcano") display controller the boot loader left running (boot argument amethyst-dpu=1,
// or 2 for more detail): which source pipe scans which address, the CTL path and the DSI interface's timing, so a later direct
// scanout can flip the pipe the panel already uses. Nothing is written. Offsets from the BluedMC-Amethyst
// android_kernel_xiaomi_sm7635-devicetrees volcano-sde-common.dtsi (relative to MDSS 0xae00000, sde-off 0x1000), converted to the
// MDP block at 0xae01000 as sheng's DisplayTimingProbe uses them: VIG 0 at 0x4000, DMA 0..2 at 0x24000/0x26000/0x28000, CTL 0..3 at
// 0x15000 + 0x1000 * n, interface 1 (DSI) at 0x35000. Only blocks the tree lists are read. Results go to the boot log rows [dpu],
// [dpu pipes0/1], [dpu ctl], [dpu vig0], [dpu ctl0] (BootLog.c), in the layout sheng's probe defines.
#pragma once
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <mach/mach_time.h>

extern "C" {
volatile uint32_t native_dpu_stats[20];
volatile uint32_t native_dpu_pipes[54];
volatile uint32_t native_dpu_more[40];
}

namespace amethyst_dpu {
constexpr uint64_t kMdp = 0xae01000, kMdpBytes = 0x83000;
constexpr uint32_t kIntfDsi = 0x35000;
constexpr uint32_t kTimingEnable = 0x6c, kConfig = 0x04, kCountEnable = 0xa8, kFrameCount = 0xac, kLineCount = 0xb0,
                   kVsyncPeriod = 0x0c, kStatus = 0x26c, kTearCheck = 0x284, kAutorefresh = 0x2b4;
// Pipe slots in sheng's layout (VIG 0..3, DMA 0..5); 0 = not present on SM7635 (left zero).
constexpr uint32_t kPipes[10] = {0x4000, 0, 0, 0, 0x24000, 0x26000, 0x28000, 0, 0, 0};
constexpr uint32_t kSrcSize = 0x00, kSrc0 = 0x14, kStride0 = 0x24, kFormat = 0x30;
constexpr uint32_t kCtl = 0x15000, kCtlStride = 0x1000, kCtlLayer0 = 0x00, kCtlFlush = 0x18, kCtlIntfActive = 0xf4;
constexpr uint32_t kPipeMore[9] = {0x08, 0x0c, 0x10, 0x18, 0x34, 0x38, 0x44, 0x48, 0x70};
constexpr uint32_t kCtlMore[7] = {0x14, 0x1c, 0xfc, 0x110, 0x12c, 0x130, 0x134};
static unsigned gLevel;

static void thread(void *, wait_result_t) {
    IOSleep(150000);    // after the render server has taken the display
    IODeviceMemory *memory = IODeviceMemory::withRange(kMdp, kMdpBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (!map) {native_dpu_stats[0] = uint32_t(-1); return;}
    volatile uint32_t *mdp = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    auto rd = [&](uint32_t offset) {return mdp[offset / 4];};
    native_dpu_stats[0] = 1;
    native_dpu_stats[1] = rd(0);
    volatile uint32_t *s = &native_dpu_stats[2];
    s[0] = rd(kIntfDsi + kTimingEnable); s[1] = rd(kIntfDsi + kConfig); s[2] = rd(kIntfDsi + kCountEnable);
    s[3] = rd(kIntfDsi + kFrameCount); s[5] = rd(kIntfDsi + kLineCount); s[6] = rd(kIntfDsi + kVsyncPeriod); s[7] = rd(kIntfDsi + kStatus);
    native_dpu_stats[0] = 2;
    const uint64_t began = mach_absolute_time();
    IOSleep(1000);
    s[4] = rd(kIntfDsi + kFrameCount);
    uint64_t elapsed = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &elapsed);
    native_dpu_stats[18] = uint32_t(elapsed / 1000);
    for (unsigned p = 0; p < 10; ++p) {
        if (!kPipes[p]) continue;
        native_dpu_pipes[4 * p] = rd(kPipes[p] + kSrcSize); native_dpu_pipes[4 * p + 1] = rd(kPipes[p] + kSrc0);
        native_dpu_pipes[4 * p + 2] = rd(kPipes[p] + kStride0); native_dpu_pipes[4 * p + 3] = rd(kPipes[p] + kFormat);
    }
    PE_Video video = {};
    if (!PE_current_console(&video)) {
        native_dpu_pipes[40] = uint32_t(video.v_baseAddr); native_dpu_pipes[41] = uint32_t(uint64_t(video.v_baseAddr) >> 32);
    }
    for (unsigned c = 0; c < 4; ++c) {
        const uint32_t b = kCtl + c * kCtlStride;
        native_dpu_pipes[42 + 3 * c] = rd(b + kCtlLayer0); native_dpu_pipes[43 + 3 * c] = rd(b + kCtlFlush);
        native_dpu_pipes[44 + 3 * c] = rd(b + kCtlIntfActive);
    }
    if (gLevel >= 2) {
        for (unsigned f = 0; f < 9; ++f) native_dpu_more[f] = rd(kPipes[0] + kPipeMore[f]);
        for (unsigned f = 0; f < 7; ++f) native_dpu_more[20 + f] = rd(kCtl + kCtlMore[f]);
        native_dpu_more[27] = rd(kIntfDsi + kTearCheck); native_dpu_more[28] = rd(kIntfDsi + kAutorefresh);
    }
    native_dpu_stats[0] = 3;
    map->release();
}

static void start(void) {
    unsigned level = 0;
    if (!PE_parse_boot_argn("amethyst-dpu", &level, sizeof level) || !level || level > 2 || native_dpu_stats[0]) return;
    gLevel = level;
    thread_t t = nullptr;
    if (kernel_thread_start(thread, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    else native_dpu_stats[0] = uint32_t(-7);
}
}  // namespace amethyst_dpu
