// Host test of AmethystDpuCore.h against a fake display controller and SMMU. The fake latches a flush at the next vsync, walks the page
// tables the way the SMMU does for every fetch, and records faults. Built and run by test-dpu-scanout.py.
#include "AmethystDpuCore.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
using namespace amethyst_scan;

constexpr uint64_t kBoot = 0xe3940000, kTablePa = 0x8c0000000ull;
constexpr uint32_t kW = 1220, kH = 2712, kBootStride = 4880, kFrameUs = 8333;
struct Fake {
    std::map<uint32_t, uint32_t> m, s;
    std::vector<uint64_t> tables = std::vector<uint64_t>(kTableBytes / 8, ~0ull);
    uint64_t now = 0, nextVsync = kFrameUs;
    uint32_t writes = 0, smmuWrites = 0, screen = uint32_t(kBoot), screenStride = kBootStride, cleaned = 0;
    uint64_t shownPa = kBoot;
    bool latches = true, bankIgnores = false, tlbStuck = false, rejectWalk = false, dsiBusy = false;
    bool running = true, neverStops = false, neverStarts = false; uint32_t frames = 0;   // the timing engine; it stops and starts at a frame's end
    uint32_t cb = 0;
    Fake() {
        m[kMdp] = 0xa0020000; m[kIntf] = 1;
        const uint32_t v = kPipes[0].base;
        m[v + kSrc0] = uint32_t(kBoot); m[v + kSrcSize] = kH << 16 | kW; m[v + kStride0] = kBootStride; m[v + kFormat] = 0x000237ff & ~(3u << 9) | 3u << 9;
        m[kCtl + kCtlIntf] = 2; m[kCtl + kCtlFetch] = 1u << 16;
        s[0x20] = 64; s[0x24] = 5u << 28 | 40; s[0x28] = 3u << 4 | 3;      // 64 pages, 40 banks, 42-bit output
        s[0x800 + 4 * 7] = 1u << 31 | 2u << 16 | 0x1c00; s[0xc00 + 4 * 7] = 3;
        s[0x800 + 4 * 9] = 1u << 31 | 0x0060; s[0xc00 + 4 * 9] = 5;
        s[0x1000 + 4 * 3] = 1u << 16; cb = (64 + 3) * 4096; s[cb + kSctlr] = 0xe0;
    }
    bool walk(uint32_t iova, uint64_t &pa) {
        if (!(s[cb + kSctlr] & 1)) {pa = iova; return true;}
        if (rejectWalk) return false;
        const uint64_t root = uint64_t(s[cb + kTtbrHi] & 0xffff) << 32 | s[cb + kTtbrLo];
        if (root != kTablePa || (s[cb + kTcr] & 63) != 28) return false;
        // T0SZ 28 with 4 KiB pages: the walk starts at level 1.
        uint64_t at = kTablePa, entry = 0;
        for (int level = 1; level <= 3; ++level) {
            const unsigned index = iova >> (39 - 9 * level) & 511;
            if (at < kTablePa || at + 4096 > kTablePa + kTableBytes) return false;
            entry = tables[(at - kTablePa) / 8 + index];
            if (!(entry & 1) || (level == 3 && !(entry & 2))) return false;
            if (level == 3 || !(entry & 2)) {
                if (!(entry & 1u << 10)) return false;
                const uint64_t mask = (1ull << (39 - 9 * level)) - 1;
                pa = (entry & 0xfffffffff000ull & ~mask) | (iova & mask); return true;
            }
            at = entry & 0xfffffffff000ull;
        }
        return false;
    }
    void fetch() {
        if (!walk(screen, shownPa)) {s[cb + kFsr] |= 2; s[cb + kFarLo] = screen; shownPa = 0;}
    }
    void advance(uint32_t us) {
        now += us;
        while (nextVsync <= now) {
            nextVsync += kFrameUs;
            const bool wanted = m[kIntf] & 1;
            if (running && !wanted && !neverStops) running = false;
            else if (!running && wanted && !neverStarts) running = true;
            if (!running) continue;
            ++frames;
            m[kIrqStatus] |= kIrqVsync;
            uint32_t &flush = m[kCtl + kCtlFlush];
            if (latches && flush & 1) {screen = m[kPipes[0].base + kSrc0]; screenStride = m[kPipes[0].base + kStride0]; flush &= ~1u;}
            fetch();
        }
    }
    uint32_t rd(uint32_t a) {
        if (a == kMdssIrqStatus) return ((m[kIrqStatus] & m[kIrqEnable]) ? 1 : 0) | (dsiBusy ? 16 : 0);
        if (a == kIntf + kIntfStatus) return running;
        if (a == kIntf + kFrameCount) return frames;
        return m[a];
    }
    void wr(uint32_t a, uint32_t v) {++writes; if (a == kIrqClear) m[kIrqStatus] &= ~v; else if (a == kCtl + kCtlFlush) m[a] |= v; else m[a] = v;}
    uint32_t srd(uint32_t a) {return a == cb + kTlbStatus ? tlbStuck : s[a];}
    void swr(uint32_t a, uint32_t v) {
        ++smmuWrites;
        if (a == cb + kFsr) {s[a] &= ~v; return;}
        if (bankIgnores && a > cb && a < cb + 4096) return;
        s[a] = v;
    }
    void barrier() {}
    void delay(uint32_t us) {advance(us);}
    void clean(const void *, size_t n) {cleaned += uint32_t(n);}
};
static int bad;
#define CHECK(x) do {if (!(x)) {printf("  FAIL line %d: %s\n", __LINE__, #x); ++bad;}} while (0)
struct Bench {
    Fake f; Core<Fake> c{f};
    Why look() {return c.discover(kBoot, kW, kH, kBootStride);}
    Why on() {return c.translate(f.tables.data(), kTablePa, kTableBytes);}
};
template <class F> static void refuses(Why expect, F change) {
    Bench b; change(b.f);
    const Why got = b.look();
    if (got != expect || b.f.writes) {printf("  FAIL expected refusal %d, got %d with %u writes\n", expect, got, b.f.writes); ++bad;}
}
template <class F> static void smmuRefuses(Why expect, bool touched, F change) {
    Bench b; CHECK(b.look() == Fine); change(b.f);
    const auto before = b.f.s;
    const Why got = b.on();
    if (got != expect) {printf("  FAIL expected SMMU refusal %d, got %d\n", expect, got); ++bad;}
    CHECK(touched == (b.f.smmuWrites != 0)); CHECK(!b.c.translating);
    CHECK(b.c.map(0, nullptr, 1) == 0);
    for (auto &entry : before) {
        const uint32_t a = entry.first;
        if (a >= b.f.cb && (a - b.f.cb == kFsr || a - b.f.cb >= kFarLo)) continue;
        if (b.f.s[a] != entry.second) {printf("  FAIL SMMU register %x not restored: %x, was %x\n", a, b.f.s[a], entry.second); ++bad;}
    }
    b.f.rejectWalk = false; b.f.advance(3 * kFrameUs); CHECK(expect == SmmuOn || b.f.shownPa == kBoot);   // the fake has no tables of a former owner
}
int main() {
    refuses(Fine, [](Fake &) {});
    refuses(BadVersion, [](Fake &f) {f.m[kMdp] = 0x90020000;});
    refuses(TimingOff, [](Fake &f) {f.m[kIntf] = 0;});
    refuses(NoPipe, [](Fake &f) {f.m[kPipes[0].base + kSrc0] = 0xb8000000;});
    refuses(ManyPipes, [](Fake &f) {f.m[kPipes[1].base + kSrc0] = uint32_t(kBoot);});
    refuses(PipeShape, [](Fake &f) {f.m[kPipes[0].base + kSrcSize] = kH << 16 | kW / 2;});
    refuses(PipeShape, [](Fake &f) {f.m[kPipes[0].base + kStride0] = 5120;});
    refuses(PipeShape, [](Fake &f) {f.m[kPipes[0].base + kMultirect] = 1;});
    refuses(PipeShape, [](Fake &f) {f.m[kPipes[0].base + kSrcXy] = 4;});
    refuses(PipeFormat, [](Fake &f) {f.m[kPipes[0].base + kFormat] |= 2u << 30;});
    refuses(PipeFormat, [](Fake &f) {f.m[kPipes[0].base + kFormat] &= ~(3u << 9);});
    refuses(NoCtl, [](Fake &f) {f.m[kCtl + kCtlIntf] = 0;});
    refuses(ManyCtls, [](Fake &f) {f.m[kCtl + kCtlStride + kCtlIntf] = 2;});
    refuses(CtlFetch, [](Fake &f) {f.m[kCtl + kCtlFetch] = 1;});
    refuses(CtlBusy, [](Fake &f) {f.m[kCtl + kCtlFlush] = 1;});
    {Bench b; CHECK(b.c.discover(0x1e3940000ull, kW, kH, kBootStride) == NoPipe);}

    smmuRefuses(SmmuLayout, false, [](Fake &f) {f.s[0x24] |= 1u << 31;});
    smmuRefuses(SmmuStream, false, [](Fake &f) {f.s[0x800 + 4 * 7] = 0;});
    smmuRefuses(SmmuStream, false, [](Fake &f) {f.s[0x800 + 4 * 7] &= ~(2u << 16);});              // 0x1c02 elsewhere
    smmuRefuses(SmmuStream, false, [](Fake &f) {f.s[0xc00 + 4 * 7] = 1u << 16;});                  // bypass, no bank
    smmuRefuses(SmmuBank, false, [](Fake &f) {f.s[0xc00 + 4 * 9] = 3;});                          // a bank someone else uses
    smmuRefuses(SmmuBank, false, [](Fake &f) {f.s[0x1000 + 4 * 3] = 0;});
    smmuRefuses(SmmuOn, false, [](Fake &f) {f.s[f.cb + kSctlr] = 0xe1;});
    smmuRefuses(SmmuIgnored, true, [](Fake &f) {f.bankIgnores = true;});
    smmuRefuses(SmmuTlb, true, [](Fake &f) {f.tlbStuck = true;});
    smmuRefuses(SmmuFault, true, [](Fake &f) {f.rejectWalk = true;});
    {Bench b; b.look(); CHECK(b.c.translate(nullptr, 0, 0) == SmmuNoTables); CHECK(!b.f.smmuWrites);}

    {   // The way it should go: two surfaces above 4 GiB in turn, then the boot frame buffer.
        Bench b; CHECK(b.look() == Fine); b.f.s[b.f.cb + kFsr] = 0x2; CHECK(b.on() == Fine);   // a stale fault does not count
        CHECK(b.f.shownPa == kBoot); CHECK(b.f.cleaned >= kTableBytes);
        std::vector<uint64_t> one(3400), two(3400);
        for (size_t i = 0; i < one.size(); ++i) {one[i] = 0x900000000ull + i * 8192; two[i] = 0xa00000000ull + i * 4096;}
        const uint32_t a = b.c.map(0, one.data(), 3400), d = b.c.map(3, two.data(), 3400);
        CHECK(a == kWindow && d == kWindow + 3 * kSlotBytes);
        b.f.m[kPipes[0].base + kStride0] = kBootStride;
        b.c.flip(a, 5120); CHECK(b.c.poll() == 0); CHECK(b.f.shownPa == kBoot);
        CHECK(b.c.settle()); CHECK(b.f.shownPa == one[0] && b.f.screenStride == 5120);
        b.c.flip(d, 5120); CHECK(b.c.settle()); CHECK(b.f.shownPa == two[0]);
        uint64_t pa = 0; CHECK(b.f.walk(a + 3399 * 4096 + 5, pa) && pa == one[3399] + 5); CHECK(!b.f.walk(a + 3400 * 4096, pa));
        CHECK(b.f.walk(0xe4940000, pa) && pa == 0xe4940000); CHECK(!b.f.walk(0x40000000, pa));
        b.c.flipBoot(); CHECK(b.c.settle()); CHECK(b.f.shownPa == kBoot && b.f.screenStride == kBootStride);
        CHECK(b.c.map(4, one.data(), 1) == 0); CHECK(b.c.map(0, one.data(), kSlotPages + 1) == 0); CHECK(b.c.map(0, one.data(), 0) == 0);
        one[5] |= 1; CHECK(b.c.map(1, one.data(), 10) == 0); one[5] = 0; CHECK(b.c.map(1, one.data(), 10) == 0);
        one[5] = 1ull << 36; CHECK(b.c.map(1, one.data(), 10) == 0);
        b.f.tlbStuck = true; CHECK(b.c.map(1, two.data(), 10) == 0);
    }
    {   // A flush that never latches: bounded, and the boot address is what a late latch would show.
        Bench b; b.look(); b.on(); b.f.latches = false;
        b.c.flip(kWindow, 5120); const uint64_t t = b.f.now; CHECK(!b.c.settle()); CHECK(b.f.now - t <= 2 * kLatchUs);
        b.c.flipBoot(); b.f.latches = true; CHECK(b.c.settle()); CHECK(b.f.shownPa == kBoot);
    }
    {   // A surface that is not mapped: the fault is seen, recorded once, and the boot frame buffer comes back.
        Bench b; b.look(); b.on();
        b.c.flip(kWindow + kSlotBytes, 5120); CHECK(!b.c.settle()); CHECK(b.c.poll() < 0 && b.c.farLo == kWindow + kSlotBytes);
        b.c.flipBoot(); b.f.advance(2 * kFrameUs); b.c.dropFault(); CHECK(b.c.settle()); CHECK(b.f.shownPa == kBoot);
    }
    {   // The screen goes off: the output stops, flips are remembered, the last one is on screen after the start.
        Bench b; b.look(); b.on();
        std::vector<uint64_t> one(3400), two(3400);
        for (size_t i = 0; i < one.size(); ++i) {one[i] = 0x900000000ull + i * 4096; two[i] = 0xa00000000ull + i * 4096;}
        const uint32_t a = b.c.map(0, one.data(), 3400), d = b.c.map(1, two.data(), 3400);
        b.c.flip(a, 5120); CHECK(b.c.settle());
        b.c.hold(); CHECK(b.c.stopTiming()); CHECK(!b.f.running);
        const uint32_t frames = b.f.frames, writes = b.f.writes;
        b.c.flip(d, 5120); b.c.flip(a, 5120); b.c.flip(d, 5120); CHECK(b.c.settle()); CHECK(b.f.writes == writes);   // no register is touched
        b.f.advance(100 * kFrameUs); CHECK(b.f.frames == frames && b.f.shownPa == one[0]);
        b.c.release(); CHECK(b.c.startTiming()); CHECK(b.f.running && b.c.settle() && b.f.shownPa == two[0] && !b.c.waiting);
        b.c.hold(); CHECK(b.c.stopTiming()); b.c.release(); CHECK(b.c.startTiming() && b.f.shownPa == two[0]);         // nothing new meanwhile
        b.f.neverStops = true; b.c.hold(); CHECK(!b.c.stopTiming()); b.c.release(); CHECK(b.f.m[kIntf] == 1);          // refused: still on
        b.c.flip(a, 5120); CHECK(b.c.settle() && b.f.shownPa == one[0]); b.f.neverStops = false;
        b.c.hold(); CHECK(b.c.stopTiming()); b.f.neverStarts = true; b.c.release(); CHECK(!b.c.startTiming());
        b.f.neverStarts = false; CHECK(b.c.startTiming());                                                            // the second try
    }
    {   // A compressed picture: its registers, and the boot loader's again for a linear one; also through a dark screen.
        Bench b; const uint32_t v = kPipes[0].base;
        for (unsigned i = 0; i < kPlaneRegCount; ++i) if (kPlaneRegs[i] != kFormat) b.f.m[v + kPlaneRegs[i]] = 0x1000 + i;
        b.f.m[v + kOpMode] = 0x200; b.f.m[kDecVersion] = 0x40030001; b.f.m[kDecStatic] = 7;
        CHECK(b.look() == Fine && b.on() == Fine && b.c.preparePacked() == Fine);
        CHECK(b.f.m[kDecStatic] == 0x101e && b.f.m[kDecControl] == 2 && b.f.m[kDecPrediction] == 1 && b.c.decoderBefore[0] == 7);
        std::map<uint32_t, uint32_t> before = b.f.m;
        std::vector<uint64_t> one(3400);
        for (size_t i = 0; i < one.size(); ++i) one[i] = 0x900000000ull + i * 4096;
        const uint32_t a = b.c.map(0, one.data(), 3400);
        const Packed p = {0x10000, 5120, 128};
        b.c.flip(a, 0, p); CHECK(b.c.settle() && b.f.shownPa == one[16] && b.f.screenStride == 5120);
        CHECK(b.f.m[v + kSrc2] == a && b.f.m[v + kStride1] == 128 && b.f.m[v + kFormat] == ((0x237ffu & ~(3u << 9)) | 3u << 9 | 2u << 30));
        CHECK(b.f.m[v + kOpMode] == 0x80000201 && b.f.m[v + 0x108] == (kH << 16 | kW) && b.f.m[v + 0x124] == 0 && b.f.m[v + kFetchConfig] == 0x40087);
        b.f.m[v + kPackedError] = 5; b.c.flip(a, 0, p); CHECK(b.c.packedErrors == 1 && b.c.packedError == 5 && b.c.packedFlips == 2);
        b.c.flipBoot(); CHECK(b.c.settle() && b.f.shownPa == kBoot);
        for (uint32_t r : kPlaneRegs) CHECK(b.f.m[v + r] == before[v + r]);
        b.c.hold(); CHECK(b.c.stopTiming()); b.c.flip(a, 0, p); b.f.m[kDecStatic] = 0; b.c.release();
        CHECK(b.c.startTiming() && b.c.settle() && b.f.shownPa == one[16] && b.f.m[kDecStatic] == 0x101e);
        b.c.hold(); CHECK(b.c.stopTiming()); b.c.flip(uint32_t(kBoot), kBootStride); b.c.release(); CHECK(b.c.startTiming() && b.f.shownPa == kBoot && b.f.m[v + kFormat] == before[v + kFormat]);
        Bench n; n.look(); CHECK(n.c.preparePacked() == PackedDecoder); const uint32_t w = n.f.writes; n.c.flip(a, 0, p); CHECK(n.f.writes == w);
    }
    {   // Vsync: counted, cleared, masked when not wanted; a line held by someone else is refused, a storm ends.
        Bench b; b.f.m[kIrqEnable] = 0xff; b.f.advance(kFrameUs); CHECK(b.c.quietLine() == Fine); CHECK(b.f.m[kIrqEnable] == 0);
        b.c.vsync(true); CHECK(!(b.f.rd(kMdssIrqStatus))); b.f.advance(kFrameUs); CHECK(b.f.rd(kMdssIrqStatus) == 1);
        CHECK(b.c.interrupt()); CHECK(!b.f.rd(kMdssIrqStatus)); CHECK(b.c.vsyncs == 1);
        b.c.vsync(false); b.f.advance(kFrameUs); CHECK(!b.f.rd(kMdssIrqStatus));
        b.c.vsync(true); for (uint32_t i = 0; i <= kEmptyLimit + 1; ++i) CHECK(!b.c.interrupt());
        CHECK(b.c.masked && !b.f.m[kIrqEnable]); b.c.vsync(true); CHECK(!b.f.m[kIrqEnable]);
        Bench n; n.f.dsiBusy = true; CHECK(n.c.quietLine() == LineBusy); CHECK(n.f.m[kIrqEnable] == 0);
    }
    printf("core: %d failure(s)\n", bad);
    return bad != 0;
}
