// SPDX-License-Identifier: BSD-2-Clause-Patent
// Direct scanout and vsync for the amethyst display controller (SM7635, DPU 10.2, one video mode DSI panel): the register logic only,
// without kernel calls, so scripts/test-dpu-scanout.py runs it against a fake register file. AmethystDpuScanout.h is the kernel side.
//
// The stage 1 bring-up follows filipnavara's NativeUfs dpuEnable / native_ufs_dpu_map (BSD-2-Clause-Patent, branch asteroids), which ran on
// the Nothing Phone 3a with the same SoC. Register facts: mainline catalog dpu_10_2_milos.h and dpu_hw_{sspp,ctl,intf}.c, the vendor
// volcano-sde-common.dtsi, volcano-sde.dtsi (stream 0x1c00 mask 2) and msm-arm-smmu-volcano.dtsi. Nothing here has run on the phone.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace amethyst_scan {
// Offsets from the MDSS base 0xae00000; the MDP block starts at +0x1000.
constexpr uint32_t kMdp = 0x1000, kMdssIrqStatus = 0x10;
constexpr uint32_t kIrqEnable = kMdp + 0x10, kIrqStatus = kMdp + 0x14, kIrqClear = kMdp + 0x18, kIrqVsync = 1u << 27;   // interface 1 vsync
constexpr uint32_t kIntf = kMdp + 0x35000, kTimingEnable = 0x000, kFrameCount = 0xac, kLineCount = 0xb0,
                   kUnderrun = 0x268, kIntfStatus = 0x26c;
constexpr uint32_t kCtl = kMdp + 0x15000, kCtlStride = 0x1000, kCtlFlush = 0x18, kCtlIntf = 0xf4, kCtlFetch = 0xfc;
struct Pipe {uint32_t base, flush, fetch;};
constexpr Pipe kPipes[4] = {{kMdp + 0x4000, 1u << 0, 1u << 16}, {kMdp + 0x24000, 1u << 11, 1u << 0},
                            {kMdp + 0x26000, 1u << 12, 1u << 1}, {kMdp + 0x28000, 1u << 24, 1u << 2}};   // VIG 0, DMA 0, 1, 2
constexpr uint32_t kSrcSize = 0x00, kSrcXy = 0x08, kSrc0 = 0x14, kStride0 = 0x24, kFormat = 0x30, kMultirect = 0x170;
// Compressed pictures (UBWC 4.0, the GPU's own format). Values as mainline's msm_mdss_6x_setup_ubwc, dpu_hw_sspp_setup_format and
// ubwc_config.c (milos: UBWC 4.0, swizzle levels 2 and 3), for the bank bit 14 of LPDDR4X, which the GPU must use as well (amethyst-gpu-bank=14).
// Plane layout as UniXNU-sheng's ShengDpu9Backend.cpp: source 0 the pixels, source 2 the flags.
constexpr uint32_t kDecVersion = 0x58, kDecStatic = 0x144, kDecControl = 0x150, kDecPrediction = 0x154;
constexpr uint32_t kDecStaticValue = 6u | 1u << 3 | (14u - 13u) << 4 | 1u << 12, kDecControlValue = 2, kDecPredictionValue = 1;
constexpr uint32_t kSrc1 = 0x18, kSrc2 = 0x1c, kSrc3 = 0x20, kStride1 = 0x28, kUnpack = 0x34, kOpMode = 0x38, kPackedControl = 0x44, kFetchConfig = 0x48,
                   kPackedError = 0x138;
constexpr uint32_t kExtraRegs[] = {0x100, 0x104, 0x108, 0x110, 0x114, 0x118, 0x120, 0x124, 0x128};   // pixel extension: left/right, top/bottom, size
constexpr uint32_t kPlaneRegs[] = {kSrc1, kSrc2, kSrc3, kStride1, kFormat, kUnpack, kOpMode, kPackedControl, kFetchConfig,
                                   0x100, 0x104, 0x108, 0x110, 0x114, 0x118, 0x120, 0x124, 0x128};
constexpr unsigned kPlaneRegCount = sizeof kPlaneRegs / sizeof *kPlaneRegs;
struct Packed {uint32_t pixels, pitch, flags;};   // where the pixels start (the flags are at 0), bytes per row of pixels and of flags; pitch 0: not compressed

// The apps SMMU at 0x15000000 (SMMUv2). Bank registers are relative to the bank's page.
constexpr uint32_t kSmmuBytes = 0xd0000, kStream = 0x1c00;
constexpr uint32_t kSctlr = 0x00, kResume = 0x08, kTcr2 = 0x10, kTtbrLo = 0x20, kTtbrHi = 0x24, kTcr = 0x30, kMair = 0x38, kFsr = 0x58,
                   kFarLo = 0x60, kFarHi = 0x64, kFsynr = 0x68, kTlbiAll = 0x618, kTlbSync = 0x7f0, kTlbStatus = 0x7f4;
constexpr uint32_t kFaults = 0xc00001feu;
// The display's view of memory: 0x80000000..0xffffffff unchanged (the boot frame buffer), and four 32 MiB slots for compositor surfaces.
constexpr uint32_t kWindow = 0x10000000u, kSlots = 4, kSlotBytes = 32u << 20, kSlotTables = kSlotBytes >> 21, kSlotPages = kSlotBytes >> 12;
constexpr size_t kTableBytes = (2 + kSlots * kSlotTables) * 4096;
constexpr uint32_t kLatchUs = 50000, kEmptyLimit = 5000;

enum Why : uint32_t {
    Fine = 0,
    BadVersion = 1, TimingOff = 2, NoPipe = 3, ManyPipes = 4, PipeShape = 5, PipeFormat = 6, NoCtl = 7, ManyCtls = 8, CtlFetch = 9, CtlBusy = 10,
    SmmuLayout = 20, SmmuStream = 21, SmmuBank = 22, SmmuOn = 23, SmmuNoTables = 24, SmmuIgnored = 25, SmmuTlb = 26, SmmuFault = 27,
    LatchTimeout = 30, RunFault = 31, MapFailed = 32, WideFailed = 33, FenceUnknown = 34,
    PackedDecoder = 35, PackedIgnored = 36,
    LineBusy = 40, AttachFailed = 41, Storm = 42, NoVsync = 43, NoMemory = 50,
};

// Io: rd/wr (MDSS), srd/swr (SMMU), barrier(), delay(us), clean(pointer, bytes).
template <class Io> class Core {
public:
    constexpr explicit Core(Io &registers) : io(registers) {}
    Io &io;
    uint32_t version = 0, size = 0, xy = 0, addr = 0, stride = 0, format = 0, fetch = 0, seen = 0;
    int pipe = -1, ctl = -1;
    uint32_t group = ~0u, bank = ~0u, cbar = 0, sctlr = 0, fsr = 0, farLo = 0, farHi = 0, fsynr = 0;
    uint32_t cb = 0;
    bool translating = false;

    // Reads only. The plane is only ever moved when the boot loader's set-up is exactly the one we know how to restore.
    Why discover(uint64_t bootPa, uint32_t width, uint32_t height, uint32_t bootStride) {
        pipe = ctl = -1;
        version = io.rd(kMdp);
        if (version >> 16 != 0xa002) return BadVersion;
        if (!(io.rd(kIntf + kTimingEnable) & 1)) return TimingOff;
        unsigned pipes = 0, ctls = 0;
        for (int p = 0; p < 4; ++p)
            if (io.rd(kPipes[p].base + kSrc0) == uint32_t(bootPa)) {++pipes; pipe = p;}
        if (bootPa >> 32 || !pipes) {pipe = -1; return NoPipe;}
        if (pipes > 1) return ManyPipes;
        const uint32_t base = kPipes[pipe].base;
        addr = io.rd(base + kSrc0); size = io.rd(base + kSrcSize); xy = io.rd(base + kSrcXy);
        stride = io.rd(base + kStride0); format = io.rd(base + kFormat);
        if (size != (height << 16 | width) || xy || (stride & 0xffff) != bootStride || bootStride > 0xffff || io.rd(base + kMultirect) & 3)
            return PipeShape;
        if (format >> 30 || (format >> 9 & 3) != 3) return PipeFormat;   // linear, 4 bytes per pixel
        for (int c = 0; c < 4; ++c)
            if (io.rd(kCtl + uint32_t(c) * kCtlStride + kCtlIntf) & 2) {++ctls; ctl = c;}
        if (!ctls) return NoCtl;
        if (ctls > 1) return ManyCtls;
        fetch = io.rd(ctlBase() + kCtlFetch);
        if (fetch && !(fetch & kPipes[pipe].fetch)) return CtlFetch;
        if (io.rd(ctlBase() + kCtlFlush) & kPipes[pipe].flush) return CtlBusy;
        return Fine;
    }

    // While the screen is off (hold), a flip is only remembered: the plane does not fetch and its clocks may be stopped. release writes the
    // last one. The caller keeps flip, hold and release apart with a lock.
    volatile bool held = false;
    bool waiting = false;
    uint32_t nextIova = 0, nextBytes = 0;
    Packed nextPacked = {};
    void hold() {held = true;}
    void release() {
        held = false;
        if (packedReady && !decoderSet()) setDecoder();      // in case the display lost it with the screen off
        if (waiting) {waiting = false; flip(nextIova, nextBytes, nextPacked);}
    }
    // The decoder for compressed pictures; the linear picture on screen does not use it. Any doubt puts it back.
    bool packedReady = false;
    uint32_t decoderVersion = 0, decoderBefore[3] = {}, packedFlips = 0, packedErrors = 0, packedError = 0;
    bool decoderSet() {return io.rd(kDecStatic) == kDecStaticValue && io.rd(kDecControl) == kDecControlValue && io.rd(kDecPrediction) == kDecPredictionValue;}
    void setDecoder() {
        io.wr(kDecStatic, kDecStaticValue); io.wr(kDecControl, kDecControlValue); io.wr(kDecPrediction, kDecPredictionValue);
        io.barrier();
    }
    Why preparePacked() {
        decoderVersion = io.rd(kDecVersion);
        if (decoderVersion >> 28 != 4) return PackedDecoder;
        for (unsigned i = 0; i < kPlaneRegCount; ++i) plane[i] = io.rd(kPipes[pipe].base + kPlaneRegs[i]);
        const uint32_t at[3] = {kDecStatic, kDecControl, kDecPrediction};
        for (int i = 0; i < 3; ++i) decoderBefore[i] = io.rd(at[i]);
        setDecoder();
        if (!decoderSet()) {
            for (int i = 0; i < 3; ++i) io.wr(at[i], decoderBefore[i]);
            io.barrier();
            return PackedIgnored;
        }
        packedReady = true;
        return Fine;
    }
    // The panel's timing engine. False: it did not stop (it is running again) or its frames do not count.
    bool stopTiming() {
        io.wr(kIntf + kTimingEnable, 0);
        io.barrier();
        for (uint32_t us = 0; us < 35000; us += 500) {
            if (!(io.rd(kIntf + kIntfStatus) & 1)) return true;
            io.delay(500);
        }
        io.wr(kIntf + kTimingEnable, 1);
        io.barrier();
        return false;
    }
    bool startTiming() {
        const uint32_t before = io.rd(kIntf + kFrameCount);
        io.wr(kIntf + kTimingEnable, 1);
        io.barrier();
        for (uint32_t us = 0; us < 40000; us += 500) {
            if (io.rd(kIntf + kIntfStatus) & 1 && io.rd(kIntf + kFrameCount) != before) return true;
            io.delay(500);
        }
        return false;
    }

    void flip(uint32_t iova, uint32_t rowBytes, Packed packed = {}) {
        if (packed.pitch && !packedReady) return;
        if (held) {nextIova = iova; nextBytes = rowBytes; nextPacked = packed; waiting = true; return;}
        const uint32_t base = kPipes[pipe].base;
        if (packed.pitch) {
            const uint32_t error = io.rd(base + kPackedError);
            if (planePacked && error & 0x7fffffffu) {packedErrors = packedErrors + 1; packedError = error;}
            io.wr(base + kPackedError, 1u << 31);
            io.wr(base + kSrc0, iova + packed.pixels);
            io.wr(base + kSrc1, 0); io.wr(base + kSrc2, iova); io.wr(base + kSrc3, 0);
            io.wr(base + kStride0, packed.pitch); io.wr(base + kStride1, packed.flags);
            io.wr(base + kFormat, (format & 0x3fffffffu) | 2u << 30);
            io.wr(base + kUnpack, 0x03010002u);                     // the GPU stores a compressed picture as red, green, blue, alpha
            io.wr(base + kPackedControl, 1u << 30);
            io.wr(base + kFetchConfig, 0x87u | (14u - 13u) << 18);
            for (unsigned i = 0; i < 9; ++i) io.wr(base + kExtraRegs[i], i % 3 == 2 ? size : 0);
            io.wr(base + kOpMode, plane[6] | 1u | 1u << 31);
            planePacked = true;
            packedFlips = packedFlips + 1;
        } else {
            if (planePacked) {
                for (unsigned i = 0; i < kPlaneRegCount; ++i) io.wr(base + kPlaneRegs[i], plane[i]);
                planePacked = false;
            }
            io.wr(base + kSrc0, iova);
            io.wr(base + kStride0, (stride & 0xffff0000u) | (rowBytes & 0xffff));   // the upper half is plane 1's
        }
        io.barrier();
        io.wr(ctlBase() + kCtlFlush, kPipes[pipe].flush);
        io.barrier();
    }
    void flipBoot() {flip(addr, stride & 0xffff);}
    // 1 the controller took the flip, 0 not yet, -1 the display's fetches fault.
    int poll() {
        if (held) return 1;
        if (faulted()) return -1;
        return io.rd(ctlBase() + kCtlFlush) & kPipes[pipe].flush ? 0 : 1;
    }
    bool settle(uint32_t limitUs = kLatchUs) {
        for (uint32_t us = 0;; us += 500) {
            const int state = poll();
            if (state) return state > 0;
            if (us >= limitUs) return false;
            io.delay(500);
        }
    }
    bool faulted() {
        if (!translating) return false;
        const uint32_t now = io.srd(cb + kFsr);
        if (!(now & kFaults)) return false;
        recordFault(now);
        return true;
    }

    // Turns on stage 1 for the display's stream with the boot frame buffer's addresses unchanged. Everything is put back on any doubt.
    Why translate(uint64_t *tables, uint64_t pa, size_t bytes) {
        const uint32_t idr0 = io.srd(0x20), idr1 = io.srd(0x24), idr2 = io.srd(0x28);
        const uint32_t pages = 1u << ((idr1 >> 28 & 7) + 1), banks = idr1 & 0xff, groups = idr0 & 0xff;
        if (idr1 >> 31 || !banks || !groups || (pages + banks) * 4096 > kSmmuBytes) return SmmuLayout;
        const uint32_t second = findGroup(groups, kStream | 2);
        group = findGroup(groups, kStream);
        if (group == ~0u || second == ~0u) return SmmuStream;
        const uint32_t s2cr = io.srd(0xc00 + 4 * group), s2crSecond = io.srd(0xc00 + 4 * second);
        if (s2cr >> 16 & 3 || s2crSecond >> 16 & 3 || (s2cr & 0xff) != (s2crSecond & 0xff)) return SmmuStream;
        bank = s2cr & 0xff;
        if (bank >= banks) return SmmuBank;
        for (uint32_t g = 0; g < groups; ++g) {   // nobody else may live in this bank
            if (g == group || g == second || !(io.srd(0x800 + 4 * g) >> 31)) continue;
            const uint32_t other = io.srd(0xc00 + 4 * g);
            if (!(other >> 16 & 3) && (other & 0xff) == bank) return SmmuBank;
        }
        cbar = io.srd(0x1000 + 4 * bank);
        if ((cbar >> 16 & 3) != 1) return SmmuBank;
        cb = (pages + bank) * 4096;
        sctlr = io.srd(cb + kSctlr);
        if (sctlr & 1) return SmmuOn;
        if (!tables || !pa || pa & 4095 || bytes < kTableBytes) return SmmuNoTables;

        // One table serves every start level: [0] points at itself (level 0 to 1, level 1 to 2 for the window), [2] and [3] are the 1 GiB
        // blocks that keep 0x80000000..0xffffffff, [128 + t] the slots' level 3 tables.
        table = tables;
        for (size_t i = 0; i < kTableBytes / 8; ++i) table[i] = 0;
        table[0] = pa | 3;
        table[2] = 0x80000000ull | kAttrs | 1;
        table[3] = 0xc0000000ull | kAttrs | 1;
        for (uint32_t t = 0; t < kSlots * kSlotTables; ++t) table[(kWindow >> 21) + t] = (pa + (2 + t) * 4096ull) | 3;
        io.clean(table, kTableBytes);

        const uint32_t cba2r = io.srd(0x1800 + 4 * bank);
        const uint32_t regs[5] = {kTtbrLo, kTtbrHi, kTcr2, kTcr, kMair};
        uint32_t old[5];
        for (int i = 0; i < 5; ++i) old[i] = io.srd(cb + regs[i]);
        const auto undo = [&](Why why) {
            io.swr(cb + kSctlr, sctlr);
            io.barrier();
            for (int i = 0; i < 5; ++i) io.swr(cb + regs[i], old[i]);
            io.swr(0x1000 + 4 * bank, cbar);
            io.swr(0x1800 + 4 * bank, cba2r);
            clearFault();
            flushTlb();
            return why;
        };
        // As Linux's arm_smmu_write_context_bank: the hypervisor traps CBAR and attaches the bank to this machine only when it is written.
        const uint32_t tcr = 28 | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23;   // 36-bit input, cacheable shareable walks, no TTBR1
        io.swr(0x1800 + 4 * bank, 1);
        io.swr(0x1000 + 4 * bank, 1u << 16 | 0xfu << 12 | 3u << 8);
        io.barrier();
        io.swr(cb + kTcr2, ((idr2 >> 4 & 15) < 5 ? idr2 >> 4 & 15 : 5) | 1u << 4 | 7u << 15);
        io.swr(cb + kTcr, tcr);
        io.swr(cb + kTtbrLo, uint32_t(pa));
        io.swr(cb + kTtbrHi, uint32_t(pa >> 32) | 1u << 16);   // ASID 1
        io.swr(cb + kMair, 0x44);                               // attribute 0: normal, not cached
        clearFault();
        io.barrier();
        if (io.srd(cb + kTtbrLo) != uint32_t(pa) || io.srd(cb + kTcr) != tcr) return undo(SmmuIgnored);
        if (!flushTlb()) return undo(SmmuTlb);
        io.swr(cb + kSctlr, 1u | 1u << 5);   // on; a fault ends the access; no fault interrupt, nobody serves it
        io.barrier();
        for (uint32_t us = 0; us < 50000; us += 500) {   // six frames of the display's own fetches
            const uint32_t now = io.srd(cb + kFsr);
            if (now & kFaults) {recordFault(now); return undo(SmmuFault);}
            io.delay(500);
        }
        translating = true;
        return Fine;
    }

    // Points a slot at 4 KiB pages and returns its display address, 0 on failure. The display must not be fetching from the slot.
    uint32_t map(unsigned slot, const uint64_t *pages, unsigned count) {
        if (!translating || slot >= kSlots || !pages || !count || count > kSlotPages) return 0;
        for (unsigned i = 0; i < count; ++i) if (!pages[i] || pages[i] & 0xfff || pages[i] >> 36) return 0;
        uint64_t *l3 = table + 1024 + size_t(slot) * kSlotTables * 512;
        for (unsigned i = 0; i < kSlotPages; ++i) l3[i] = i < count ? pages[i] | kAttrs | 3 : 0;
        io.clean(l3, kSlotTables * 4096);
        return flushTlb() ? kWindow + slot * kSlotBytes : 0;
    }

    // Vsync. The line is shared by the whole MDSS (DSI included), so it must be quiet once our own sources are off.
    Why quietLine() {
        io.wr(kIrqEnable, 0);
        io.wr(kIrqClear, io.rd(kIrqStatus));
        io.barrier();
        return io.rd(kMdssIrqStatus) ? LineBusy : Fine;
    }
    void vsync(bool on) {
        if (on && masked) return;
        if (on) io.wr(kIrqClear, kIrqVsync);
        io.wr(kIrqEnable, on ? kIrqVsync : 0);
        io.barrier();
    }
    // In the interrupt handler: true for a vsync. A line that stays high with nothing to clear is masked at our end.
    bool interrupt() {
        const uint32_t status = io.rd(kIrqStatus);
        if (status) {io.wr(kIrqClear, status); io.barrier();}
        if (status & kIrqVsync) {empty = 0; vsyncs = vsyncs + 1; return true;}
        strays = strays + 1;
        empty = empty + 1;
        if (empty > kEmptyLimit && !masked) {masked = true; io.wr(kIrqEnable, 0); io.barrier();}
        return false;
    }
    volatile uint32_t vsyncs = 0, strays = 0, empty = 0;
    volatile bool masked = false;

private:
    uint32_t plane[kPlaneRegCount] = {};   // the boot loader's
    bool planePacked = false;
    static constexpr uint64_t kAttrs = 1ull << 10 | 1ull << 6;   // access flag, read and write, attribute 0
    uint64_t *table = nullptr;
    uint32_t ctlBase() const {return kCtl + uint32_t(ctl) * kCtlStride;}
    uint32_t findGroup(uint32_t groups, uint32_t stream) {
        uint32_t found = ~0u;
        for (uint32_t g = 0; g < groups; ++g) {
            const uint32_t smr = io.srd(0x800 + 4 * g);
            if (!(smr >> 31) || ((smr ^ stream) & 0x7fff & ~(smr >> 16))) continue;
            if (found != ~0u) return ~0u;
            found = g;
        }
        return found;
    }
    bool flushTlb() {
        io.swr(cb + kTlbiAll, 0);
        io.swr(cb + kTlbSync, 0);
        io.barrier();
        for (unsigned spin = 0; spin < 1000; ++spin) {
            if (!(io.srd(cb + kTlbStatus) & 1)) return true;
            io.delay(5);
        }
        return false;
    }
    void recordFault(uint32_t now) {
        if (fsr) return;   // the first one tells the story
        fsr = now; farLo = io.srd(cb + kFarLo); farHi = io.srd(cb + kFarHi); fsynr = io.srd(cb + kFsynr);
    }
    void clearFault() {
        const uint32_t now = io.srd(cb + kFsr);
        if (now & 1u << 30) io.swr(cb + kResume, 1);
        if (now & kFaults) io.swr(cb + kFsr, now);
    }
public:
    void dropFault() {if (translating) {clearFault(); io.barrier();}}
};
}  // namespace amethyst_scan
