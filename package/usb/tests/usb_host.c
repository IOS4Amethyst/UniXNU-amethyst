/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for package/usb: a register model of the GCC, PHY, repeater, SMMU and DWC3 device core, with a scripted computer. The model
 * follows the documented behaviour; it shows the code is consistent, not that the phone's port works. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../UsbHw.h"
#include "../UsbGadget.h"
#include "../UsbRole.h"

#define PA 0x8c0040000ull
struct ep {uint32_t par[3], cmd; int cfg, res, running, stalled; uint64_t trb; unsigned mps, type, fifo;};
static struct model {
    uint32_t gcc[0x40000 / 4], ctl[0x100000 / 4], phy[0x200 / 4], eud, smmu[0xd0000 / 4];
    uint8_t rpt[256];
    struct ep ep[32];
    uint32_t ev_wr, ev_count;
    uint64_t us;
    unsigned writes, rpt_writes, forbidden, hung, resets;
    int gdsc_dead, rcg_dead, clock_dead, cmd_dead, cmd_status, halt_dead, rpt_dead, rpt_bus, phy_dead, reset_dead, never_halt_events;
} m;
static uint8_t *mem;

static int powered(void)
{
    return (m.gcc[GccGdsc / 4] >> 31) && !(m.gcc[GccBcr / 4] & 1) && (m.gcc[GccMaster / 4] & 0x80000001u) == 1 &&
           (m.gcc[GccCfgNoc / 4] & 0x80000001u) == 1;
}
static void ctl_reset(void)
{
    memset(m.ctl, 0, sizeof m.ctl); memset(m.ep, 0, sizeof m.ep);
    m.ctl[0xc120 / 4] = 0x33313130; m.ctl[0xc70c / 4] = 1u << 22; m.ctl[0xc110 / 4] = 0x30c13004; m.ctl[0xc200 / 4] = 0x2540;
    m.ctl[0xc2c0 / 4] = 1u << 17; m.ctl[0xc700 / 4] = 0x00480804; m.ctl[0xc704 / 4] = 0x00f00000 | 3u << 5;
    m.ev_wr = m.ev_count = 0; ++m.resets;
}
static struct usb_trb *trb_at(uint64_t pa) {assert(pa >= PA && pa + 16 <= PA + UgBytes && !(pa & 15)); return (struct usb_trb *)(void *)(mem + (pa - PA));}
static void event(uint32_t e)
{
    assert(m.ctl[0xc408 / 4] == (1u << 31 | UgEventBytes));
    assert(m.ev_count + 4 <= UgEventBytes);
    const uint64_t at = (uint64_t)m.ctl[0xc404 / 4] << 32 | m.ctl[0xc400 / 4];
    assert(at == PA + UgEvents);
    memcpy(mem + UgEvents + m.ev_wr, &e, 4);
    m.ev_wr = (m.ev_wr + 4) % UgEventBytes; m.ev_count += 4;
}
static void ep_event(unsigned ep, unsigned type, unsigned status) {event(ep << 1 | type << 6 | status << 12);}
static void dev_event(unsigned type) {event(1 | type << 8);}
static void ep_command(unsigned n, uint32_t v)
{
    struct ep *e = &m.ep[n];
    if (!(v & (1u << 10))) return;
    if (m.cmd_dead) {e->cmd = v; return;}
    assert(!(m.ctl[0xc200 / 4] & (1u << 6 | 1u << 8)));      /* a suspended PHY would hang the command */
    uint32_t resource = 0;
    switch (v & 15) {
    case 9: assert(n == 0); break;
    case 1:
        assert(e->par[1] >> 25 == n);
        e->type = (e->par[0] >> 1) & 3; e->mps = (e->par[0] >> 3) & 0x7ff; e->fifo = (e->par[0] >> 17) & 31; e->cfg = 1;
        assert(e->fifo == (n & 1 ? n >> 1 : 0));
        break;
    case 2: assert(e->cfg && e->par[0] == 1); e->res = 1; break;
    case 4: e->stalled = 1; break;
    case 5: e->stalled = 0; break;
    case 6: {
        assert(e->cfg && e->res && !e->running);
        assert(m.ctl[0xc720 / 4] & (1u << n));
        e->trb = (uint64_t)e->par[0] << 32 | e->par[1];
        const struct usb_trb *t = trb_at(e->trb);
        assert((t->ctrl & 0xc03) == 0xc03);                  /* HWO, LST, ISP, IOC */
        const uint64_t b = (uint64_t)t->bph << 32 | t->bpl;
        assert(b >= PA && b + (t->size & 0xffffff) <= PA + UgBytes);
        if (!(n & 1) && ((t->ctrl >> 4) & 63) != 3 && ((t->ctrl >> 4) & 63) != 4 && ((t->ctrl >> 4) & 63) != 2)
            assert((t->size & 0xffffff) % e->mps == 0);      /* OUT buffers are whole packets */
        e->running = 1; e->stalled = n ? e->stalled : 0; resource = n + 1;
        break;
    }
    case 8: assert(((v >> 16) & 0x7f) == n + 1); e->running = 0; break;
    default: assert(!"unexpected command");
    }
    e->cmd = (v & ~(1u << 10) & 0xffff0fff & ~(0x7fu << 16)) | resource << 16 | (uint32_t)m.cmd_status << 12;
}
static uint32_t rd(void *c, enum usb_block b, uint32_t o)
{
    (void)c;
    if (b == UsbGcc) {
        uint32_t v = m.gcc[o / 4];
        return v;
    }
    if (b == UsbEud) {if (!powered()) ++m.hung; return m.eud;}
    if (b == UsbPhy) {if (m.gcc[GccPhyBcr / 4] & 1) ++m.hung; return m.phy[o / 4];}
    if (!powered()) {++m.hung; return 0xffffffffu;}
    if (o == 0xc40c) return m.ev_count;
    if (o >= 0xc800 && o < 0xca00) {const struct ep *e = &m.ep[(o - 0xc800) / 16]; return (o & 15) == 12 ? e->cmd : e->par[2 - (o & 15) / 4];}
    return m.ctl[o / 4];
}
static void wr(void *c, enum usb_block b, uint32_t o, uint32_t v)
{
    (void)c; ++m.writes;
    if (!usb_hw_may_write(b, o)) {++m.forbidden; return;}
    if (b == UsbGcc) {
        const uint32_t old = m.gcc[o / 4];
        if (o == GccGdsc) v = (v & 0x7fffffffu) | (!(v & 1) && !m.gdsc_dead ? 1u << 31 : 0);
        else if (o == GccMasterCmd || o == GccMockCmd) {if (!m.rcg_dead) v &= ~1u;}
        else if (o == GccMaster || o == GccSleep || o == GccMock || o == GccCfgNoc || o == GccAggre)
            v = (v & 0x7fffffffu) | ((v & 1) && !m.clock_dead && (m.gcc[GccGdsc / 4] >> 31) ? 0 : 1u << 31);
        m.gcc[o / 4] = v;
        if (o == GccBcr && (old & 1) && !(v & 1)) ctl_reset();
        if (o == GccPhyBcr && (v & 1)) memset(m.phy, 0, sizeof m.phy);
        return;
    }
    if (b == UsbPhy) {if (!m.phy_dead) m.phy[o / 4] = v; return;}
    if (!powered()) {++m.hung; return;}
    if (o == 0xc40c) {assert(v <= m.ev_count); m.ev_count -= v; return;}
    if (o == 0xc704) {
        if (v & (1u << 30)) {if (!m.reset_dead) {const uint32_t g = m.ctl[0xc200 / 4]; ctl_reset(); m.ctl[0xc200 / 4] = g; v = m.ctl[0xc704 / 4];}}
        if (v >> 31) m.ctl[0xc70c / 4] &= ~(1u << 22);
        else if (!m.halt_dead) {
            if (m.never_halt_events && m.ev_count) {m.ctl[o / 4] = v; return;}
            m.ctl[0xc70c / 4] |= 1u << 22;
        }
    }
    if (o >= 0xc800 && o < 0xca00) {
        const unsigned n = (o - 0xc800) / 16;
        if ((o & 15) == 12) ep_command(n, v); else m.ep[n].par[2 - (o & 15) / 4] = v;
        return;
    }
    m.ctl[o / 4] = v;
}
static int rpt_rd(void *c, uint8_t r, uint8_t *v)
{
    (void)c;
    if (m.rpt_bus) return -1;
    *v = r == 8 ? (uint8_t)((m.rpt[0x46] & 0x80) && !m.rpt_dead ? 0x80 : 0) : m.rpt[r];
    return 0;
}
static int rpt_wr(void *c, uint8_t r, uint8_t v)
{
    (void)c; ++m.rpt_writes;
    if (!usb_rpt_may_write(r)) ++m.forbidden;
    if (m.rpt_bus) return -1;
    m.rpt[r] = v;
    return 0;
}
static void delay(void *c, uint32_t us) {(void)c; m.us += us;}
static const struct usb_io io = {0, rd, wr, rpt_rd, rpt_wr, delay};

static uint32_t srd(void *c, unsigned o) {(void)c; return m.smmu[o / 4];}
static void swr(void *c, unsigned o, uint32_t v) {(void)c; ++m.writes; m.smmu[o / 4] = v;}
static const struct smmu_io smmu = {0, srd, swr};

static void boot(void)
{
    memset(&m, 0, sizeof m);
    ctl_reset(); m.resets = 0;
    const uint32_t off[] = {GccMaster, GccSleep, GccMock, GccCfgNoc, GccAggre};
    for (unsigned i = 0; i < 5; ++i) m.gcc[off[i] / 4] = 1u << 31;
    m.gcc[GccGdsc / 4] = 1;
    m.smmu[0x20 / 4] = 1u << 30 | 64; m.smmu[0x24 / 4] = 5u << 28 | 72; m.smmu[0x28 / 4] = 1u << 12 | 0x222;
    memset(mem, 0xee, UgBytes);
}

/* ---- the computer ---- */
static struct usb_gadget g;
static void finish(unsigned ep, uint32_t moved, unsigned status)
{
    struct usb_trb *t = trb_at(m.ep[ep].trb);
    assert(m.ep[ep].running && (t->ctrl & 1));
    t->size = (t->size & 0xffffff) - moved; t->ctrl &= ~1u;
    m.ep[ep].running = 0;
    ep_event(ep, 1, status);
}
static void send_setup(const uint8_t s[8])
{
    assert(m.ep[0].running && ((trb_at(m.ep[0].trb)->ctrl >> 4) & 63) == 2);
    memcpy(mem + UgSetup, s, 8);
    finish(0, 8, 0);
    ug_poll(&g);
}
static void status_stage(unsigned ep, unsigned type)
{
    assert(!m.ep[ep].running);
    ep_event(ep, 3, 2); ug_poll(&g);
    assert(m.ep[ep].running && ((trb_at(m.ep[ep].trb)->ctrl >> 4) & 63) == type);
    finish(ep, 0, 0); ug_poll(&g);
    assert(m.ep[0].running);
}
static int control_in(uint8_t rt, uint8_t rq, unsigned value, unsigned index, unsigned length, uint8_t *out)
{
    const uint8_t s[8] = {rt, rq, (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)index, (uint8_t)(index >> 8), (uint8_t)length, (uint8_t)(length >> 8)};
    const unsigned stalls = g.stalls;
    send_setup(s);
    if (g.stalls != stalls) return -1;
    struct usb_trb *t = trb_at(m.ep[1].trb);
    const uint32_t n = t->size & 0xffffff;
    assert(((t->ctrl >> 4) & 63) == 5 && n <= length);
    assert(n == length || n % 64);
    memcpy(out, mem + (((uint64_t)t->bph << 32 | t->bpl) - PA), n);
    finish(1, n, 0); ug_poll(&g);
    status_stage(0, 4);
    return (int)n;
}
static int control_none(uint8_t rt, uint8_t rq, unsigned value, unsigned index)
{
    const uint8_t s[8] = {rt, rq, (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)index, (uint8_t)(index >> 8), 0, 0};
    const unsigned stalls = g.stalls;
    send_setup(s);
    if (g.stalls != stalls) return -1;
    status_stage(1, 3);
    return 0;
}
static uint8_t logbytes[1 << 16];
static struct usb_ring ring = {logbytes, sizeof logbytes, 0, 0, 0};
static uint32_t source(void *c, uint8_t *out, uint32_t max) {return usb_ring_get(c, out, max);}
static void plug(unsigned speed)
{
    dev_event(1); m.ctl[0xc70c / 4] = (m.ctl[0xc70c / 4] & ~7u) | speed; dev_event(2);
    ug_poll(&g);
    assert(g.speed == speed && !g.configured && m.ep[0].mps == 64);
}
static void enumerate(unsigned speed)
{
    uint8_t d[256];
    plug(speed);
    assert(control_in(0x80, 6, 0x100, 0, 64, d) == 18 && d[1] == 1);
    dev_event(1); dev_event(2); ug_poll(&g);
    assert(!control_none(0, 5, 23, 0) && ((m.ctl[0xc700 / 4] >> 3) & 0x7f) == 23);
    assert(control_in(0x80, 6, 0x100, 0, 18, d) == 18);
    assert(control_in(0x80, 6, 0x200, 0, 9, d) == 9 && d[2] == 67);
    assert(control_in(0x80, 6, 0x200, 0, 255, d) == 67 && (d[57] | d[58] << 8) == (speed ? 64 : 512) && d[8] == 250);
    unsigned at = 0, eps = 0; while (at < 67) {assert(d[at]); eps += d[at + 1] == 5; at += d[at];} assert(at == 67 && eps == 3);
    assert(control_in(0x80, 6, 0x300, 0, 255, d) == 4);
    assert(control_in(0x80, 6, 0x302, 0x409, 255, d) == 2 + 2 * 19 && d[2] == 'a');
    assert(control_in(0x80, 6, 0x600, 0, 10, d) == 10);
    assert(control_in(0x80, 6, 0xf00, 0, 5, d) == -1);       /* no BOS */
    assert(control_none(0, 9, 7, 0) == -1);
    assert(!control_none(0, 9, 1, 0) && g.configured);
    assert(m.ep[2].mps == (speed ? 64 : 512) && m.ep[2].running && !m.ep[3].running && m.ep[3].fifo == 1);
    assert(control_in(0x80, 8, 0, 0, 1, d) == 1 && d[0] == 1);
}
static uint32_t receive(uint8_t *out)                         /* one bulk IN transfer, 0 if none is offered */
{
    if (!m.ep[3].running) return 0;
    struct usb_trb *t = trb_at(m.ep[3].trb);
    const uint32_t n = t->size & 0xffffff;
    assert(n && n % 64);
    memcpy(out, mem + (((uint64_t)t->bph << 32 | t->bpl) - PA), n);
    finish(3, n, 0); ug_poll(&g);
    return n;
}
static void up(void)
{
    uint32_t id, slot, old;
    boot();
    assert(!usb_hw_core_on(&io, &id) && id == 0x33313130);
    assert(!usb_smmu_attach(&smmu, PA, UgBytes, 0, &slot, &old));
    assert(!usb_hw_phy_on(&io));
    usb_hw_session(&io, 1);
    ring.head = ring.tail = 0;
    assert(!ug_start(&g, &io, mem, PA, source, &ring));
    assert(m.ep[0].running && (m.ctl[0xc704 / 4] >> 31) && ((m.ctl[0xc110 / 4] >> 12) & 3) == 2 && !(m.ctl[0xc700 / 4] & 7));
}

static void test_survey(void)
{
    struct usb_survey s;
    boot();
    usb_hw_survey(&io, &smmu, &s);
    assert(!s.powered && !s.id && !m.hung && !m.writes && !m.rpt_writes && !s.smmu_matches);
    uint32_t id; assert(!usb_hw_core_on(&io, &id));
    m.smmu[(0x800 + 4 * 9) / 4] = 0x80000040u; m.smmu[(0xc00 + 4 * 9) / 4] = 5; m.gcc[GccPhyBcr / 4] = 1;
    m.writes = 0;
    usb_hw_survey(&io, &smmu, &s);
    assert(s.powered && s.id == 0x33313130 && s.smmu_matches == 1 && s.smmu_slot == 9 && s.s2cr == 5 && !m.writes && !m.rpt_writes && !m.hung);
    puts("survey: reads only, and touches no unclocked block");
}
static void test_hw(void)
{
    uint32_t id;
    boot(); assert(!usb_hw_core_on(&io, &id) && !usb_hw_phy_on(&io));
    assert(m.gcc[GccMasterCfg / 4] == 0x608 && !m.gcc[GccMockCfg / 4] && !m.hung && !m.forbidden && m.resets == 1);
    assert((m.ctl[QsGeneral / 4] & 0x109) == 9);
    static const uint8_t tune[12] = {0, 0xe, 1, 7, 1, 3, 0, 7, 2, 3, 1, 2};
    assert(!memcmp(m.rpt + 0x50, tune, 12) && m.rpt[0x46] == 0x80 && !m.rpt[0xe8] && !m.rpt[0xed]);
    assert(m.phy[0x54 / 4] == 0x0b && m.phy[0x5c / 4] == 0x90 && m.phy[0x60 / 4] == 1 && m.phy[0x58 / 4] == 0 && m.phy[0x68 / 4] == 0x21 &&
           m.phy[0x6c / 4] == 0x50 && m.phy[0x64 / 4] == 0x14 && m.phy[0x50 / 4] == 0 && m.phy[0x94 / 4] == 0 && m.phy[0x3c / 4] == 1);
    usb_hw_session(&io, 1); assert((m.ctl[QsHsPhy / 4] & 0x10100000u) == 0x10100000u);
    usb_hw_session(&io, 0); assert(!(m.ctl[QsHsPhy / 4] & 0x10100000u));
    usb_hw_phy_off(&io); assert((m.gcc[GccPhyBcr / 4] & 1) && !(m.rpt[0x46] & 0x80));

    boot(); m.gdsc_dead = 1; assert(usb_hw_core_on(&io, &id) == UsbErrGdsc);
    boot(); m.rcg_dead = 1; assert(usb_hw_core_on(&io, &id) == UsbErrRcg);
    boot(); m.clock_dead = 1; assert(usb_hw_core_on(&io, &id) == UsbErrClock && !m.hung);
    /* left running by the boot loader: halted first; not reset when it does not halt, or is a busy host */
    boot(); assert(!usb_hw_core_on(&io, &id)); m.ctl[0xc704 / 4] |= 1u << 31; m.ctl[0xc70c / 4] = 0; m.ev_count = 8; m.resets = 0;
    assert(!usb_hw_core_on(&io, &id) && m.resets == 1);
    m.ctl[0xc704 / 4] |= 1u << 31; m.ctl[0xc70c / 4] = 0; m.halt_dead = 1; m.resets = 0;
    assert(usb_hw_core_on(&io, &id) == UsbErrHalt && !m.resets);
    m.halt_dead = 0; m.ctl[0xc110 / 4] = 1u << 12; m.ctl[0] = 0x20;
    assert(usb_hw_core_on(&io, &id) == UsbErrHostBusy && !m.resets);
    m.ctl[0x24 / 4] = 1; assert(!usb_hw_core_on(&io, &id));

    m.eud = 1; const unsigned w = m.writes; assert(usb_hw_phy_on(&io) == UsbErrEud && m.writes == w && !m.rpt_writes); m.eud = 0;
    m.rpt_dead = 1; assert(usb_hw_phy_on(&io) == UsbErrRptStatus); m.rpt_dead = 0;
    m.rpt_bus = 1; assert(usb_hw_phy_on(&io) == UsbErrRptBus); m.rpt_bus = 0;
    m.phy_dead = 1; assert(usb_hw_phy_on(&io) == UsbErrPhy); m.phy_dead = 0;
    /* the write lists: the charger and every other PMIC register, the USB 3 PHY domain and the debugger are out of reach */
    assert(!usb_rpt_may_write(0x40) && !usb_rpt_may_write(0x41) && !usb_rpt_may_write(0x5c) && !usb_hw_may_write(UsbEud, 0) &&
           !usb_hw_may_write(UsbGcc, 0x5000c) && !usb_hw_may_write(UsbGcc, 0) && !usb_hw_may_write(UsbCtl, 0x420) && !usb_hw_may_write(UsbGcc, 0x39001));
    puts("hardware: clock, reset, PHY and repeater values; every failure is bounded and stops there");
}
static void test_smmu(void)
{
    uint32_t slot, old;
    boot(); m.smmu[0x800 / 4] = 0x80000563u; m.smmu[0xc00 / 4] = 71;  /* another stream already in the pass-through bank (touch) */
    const unsigned cb = ((1u << 6) + 71) * 4096;
    m.smmu[(0x1000 + 4 * 71) / 4] = 0x10000; m.smmu[(0x1800 + 4 * 71) / 4] = 1; assert(!m.smmu[cb / 4]);
    assert(!usb_smmu_attach(&smmu, PA, UgBytes, 0, &slot, &old) && slot == 1 && old == 0xffffffffu && m.smmu[0x804 / 4] == 0x80000040u && m.smmu[0xc04 / 4] == 71);
    assert(!usb_smmu_attach(&smmu, PA, UgBytes, 0, &slot, &old) && slot == 1);                     /* again: reused */
    m.smmu[0xc04 / 4] = 6; const unsigned w = m.writes;                                             /* the boot loader's bank */
    assert(usb_smmu_attach(&smmu, PA, UgBytes, 0, &slot, &old) && m.writes == w && old == 6);
    assert(!usb_smmu_attach(&smmu, PA, UgBytes, 1, &slot, &old) && slot == 1 && old == 6 && m.smmu[0xc04 / 4] == 71);
    m.smmu[0xc04 / 4] = 6; m.smmu[0x804 / 4] = 0x80000040u | 0xfu << 16;                            /* a mask covers other devices */
    assert(usb_smmu_attach(&smmu, PA, UgBytes, 1, &slot, &old) && m.smmu[0xc04 / 4] == 6);
    assert(m.smmu[0x800 / 4] == 0x80000563u && m.smmu[0xc00 / 4] == 71);
    puts("smmu: new, reused and taken-over mapping; shared mappings are refused");
}
static void test_gadget(void)
{
    static uint8_t got[UgInBytes], want[60000], all[70000];
    uint8_t d[64];
    for (unsigned speed = 0; speed < 2; ++speed) {
        up(); enumerate(speed);
        assert(usb_ring_put(&ring, "early\n", 6));
        ug_poll(&g); assert(!receive(got));                   /* nobody has opened the port */
        assert(!control_none(0x21, 0x22, 3, 0) && g.dtr);
        ug_poll(&g); assert(receive(got) == 6 && !memcmp(got, "early\n", 6) && g.sent == 6);
        /* line coding, out and back */
        const uint8_t lc[8] = {0x21, 0x20, 0, 0, 0, 0, 7, 0}, coding[7] = {0, 0x10, 0x0e, 0, 0, 0, 8};
        send_setup(lc); assert(m.ep[0].running); memcpy(mem + UgEp0Data, coding, 7); finish(0, 7, 0); ug_poll(&g); status_stage(1, 4);
        assert(control_in(0xa1, 0x21, 0, 0, 7, d) == 7 && !memcmp(d, coding, 7));
        /* bulk, all lengths near a packet boundary, content intact */
        for (unsigned i = 0; i < sizeof want; ++i) want[i] = (uint8_t)('a' + i * 7 % 26);
        assert(usb_ring_put(&ring, (char *)want, sizeof want));
        uint32_t have = 0, n; ug_poll(&g); while ((n = receive(got))) {memcpy(all + have, got, n); have += n;}
        assert(have == sizeof want && !memcmp(all, want, have));
        for (uint32_t len = 60; len < 70; ++len) {
            assert(usb_ring_put(&ring, (char *)want, len)); ug_poll(&g);
            n = receive(got); assert(n == len + (len == 64) && !memcmp(got, want, len) && (len != 64 || got[64] == '\n'));
        }
        /* what the computer types is discarded and the buffer offered again */
        for (int i = 0; i < 5; ++i) {memcpy(mem + UgOut, "reboot\n", 7); finish(2, 7, 0); ug_poll(&g); assert(m.ep[2].running);}
        /* halt and clear on the data endpoints */
        assert(!control_none(2, 3, 0, 0x81) && m.ep[3].stalled && control_in(0x82, 0, 0, 0x81, 2, d) == 2 && d[0] == 1);
        assert(usb_ring_put(&ring, "x", 1)); ug_poll(&g); assert(!m.ep[3].running);
        assert(!control_none(2, 1, 0, 0x81) && !m.ep[3].stalled); ug_poll(&g); assert(receive(got) == 1);
        assert(!control_none(2, 3, 0, 1) && !control_none(2, 1, 0, 1) && m.ep[2].running);
        assert(control_none(2, 3, 0, 0x83) == -1 && control_in(0xc0, 1, 0, 0, 8, d) == -1 && control_none(0x40, 1, 0, 0) == -1);
        /* a reset with a data transfer in flight, then a second enumeration */
        assert(usb_ring_put(&ring, "lost", 4)); ug_poll(&g); assert(m.ep[3].running);
        dev_event(1); ug_poll(&g); assert(!g.configured && !m.ep[2].running && !m.ep[3].running && m.ep[0].running && !((m.ctl[0xc700 / 4] >> 3) & 0x7f));
        enumerate(speed);
        /* a reset in the middle of a control transfer */
        const uint8_t get[8] = {0x80, 6, 0, 1, 0, 0, 18, 0};
        send_setup(get); assert(m.ep[1].running); enumerate(speed);
        send_setup(get); finish(1, 18, 0); ug_poll(&g); enumerate(speed);
        /* wrong direction: stall and listen again */
        send_setup(get); ep_event(0, 3, 1); ug_poll(&g); assert(m.ep[0].running && !m.ep[1].running);
        assert(control_in(0x80, 6, 0x100, 0, 18, d) == 18);
        /* the status request may come before the data's completion is read */
        send_setup(get); finish(1, 18, 0); ep_event(0, 3, 2); ug_poll(&g); assert(m.ep[0].running); finish(0, 0, 0); ug_poll(&g);
        assert(control_in(0x80, 6, 0x100, 0, 18, d) == 18);
        assert(!control_none(0, 9, 0, 0) && !g.configured && !m.ep[2].running);
        dev_event(0); ug_poll(&g); assert(g.disconnects == 1);
        assert(!g.cmd_errors && !g.cmd_timeouts && !g.bad_events && !m.forbidden && !m.hung);
        assert(!ug_stop(&g) && !(m.ctl[0xc704 / 4] >> 31));
    }
    puts("gadget: enumeration at high and full speed, log transfer, stalls, resets, unplug");
}
static void test_events(void)
{
    up(); enumerate(0);
    for (unsigned i = 0; i < 5000; ++i) {                      /* wraps the 1024-entry ring several times with batches of all sizes */
        const unsigned n = i % 37;
        for (unsigned k = 0; k < n; ++k) dev_event(3);
        assert(ug_poll(&g) == n && !m.ev_count && g.event_at == m.ev_wr);
    }
    for (unsigned k = 0; k < 1024; ++k) dev_event(3);           /* completely full */
    assert(ug_poll(&g) == 1024 && !m.ev_count);
    event(1 | 0x55 << 1); event(30u << 1 | 1u << 6); ug_poll(&g); assert(g.bad_events == 2);
    ep_event(3, 1, 0); ug_poll(&g);                             /* completion of a transfer that was already ended */
    m.ev_count = 0xfffc; assert(!ug_poll(&g) && g.bad_events == 3); m.ev_count = 0;
    /* stop acknowledges what is pending, and says so when the controller does not halt */
    dev_event(3); m.never_halt_events = 1; ug_stop(&g);
    up(); m.halt_dead = 1; const uint64_t t = m.us; assert(ug_stop(&g) == -1 && m.us - t < 200000);
    /* commands that fail or never finish */
    uint32_t id;
    boot(); assert(!usb_hw_core_on(&io, &id)); m.cmd_dead = 1; assert(ug_start(&g, &io, mem, PA, source, &ring) == -3 && g.cmd_timeouts);
    assert(!ug_poll(&g));
    boot(); assert(!usb_hw_core_on(&io, &id)); m.cmd_status = 1; assert(ug_start(&g, &io, mem, PA, source, &ring) == -3 && g.cmd_errors);
    boot(); assert(!usb_hw_core_on(&io, &id)); m.reset_dead = 1; assert(ug_start(&g, &io, mem, PA, source, &ring) == -2);
    assert(ug_start(&g, &io, mem, PA + 16, source, &ring) == -1);
    puts("events: ring wrap, overflow, unknown and late events; bounded stop and command failures");
}
/* Any bytes as setup packets and events: the model's assertions and the sanitizers are the check. */
static void test_random(void)
{
    uint8_t got[UgInBytes];
    srand(7);
    up(); enumerate(0);
    for (unsigned i = 0; i < 200000; ++i) {
        const unsigned pick = (unsigned)rand() % 12;
        if (pick < 5 && m.ep[0].running && ((trb_at(m.ep[0].trb)->ctrl >> 4) & 63) == 2) {
            uint8_t s[8]; for (unsigned k = 0; k < 8; ++k) s[k] = (uint8_t)rand();
            static const uint8_t types[] = {0, 1, 2, 0x80, 0x81, 0x82, 0x21, 0xa1};
            if (rand() % 4) {s[0] = types[rand() % 8]; s[1] %= 12; s[3] %= 8; s[2] %= 4; s[5] = 0; s[7] = 0;}
            if (rand() % 3 == 0) s[6] = 0;
            memcpy(mem + UgSetup, s, 8); finish(0, 8, 0);
        } else if (pick < 8) {
            const unsigned ep = (unsigned)rand() % 4;
            if (m.ep[ep].running && ep < 2 && ((trb_at(m.ep[ep].trb)->ctrl >> 4) & 63) != 2) {
                const uint32_t n = trb_at(m.ep[ep].trb)->size & 0xffffff; finish(ep, n ? (uint32_t)rand() % (n + 1) : 0, 0);
            } else if (ep >= 2 && m.ep[ep].running) finish(ep, 0, 0);
        } else if (pick < 10) ep_event((unsigned)rand() % 2, 3, 1 + (unsigned)rand() % 2);
        else if (pick == 10 && rand() % 20 == 0) {dev_event(1); dev_event(2);}
        else if (rand() % 4 == 0) usb_ring_put(&ring, "some text", 9);
        ug_poll(&g);
        assert(m.ep[0].running || m.ep[1].running || g.phase == UgWaitStatus);   /* never deaf */
        if (rand() % 3 == 0) receive(got);
    }
    assert(!m.forbidden && !m.hung && !g.cmd_errors);
    dev_event(1); ug_poll(&g); enumerate(0);
    puts("random: 200000 steps of hostile traffic, then a clean enumeration");
}
static void test_role(void)
{
    struct usb_role_state s = {0};
    assert(usb_role_wanted(1, 1, 3, 0) == RoleDevice && usb_role_wanted(1, 1, -1, 0) == RoleDevice && usb_role_wanted(1, 1, 0, 0) == RoleDevice);
    assert(!usb_role_wanted(1, 2, 2, 0) && !usb_role_wanted(1, 2, 3, 0) && !usb_role_wanted(1, 2, -1, 0) && !usb_role_wanted(1, 1, 2, 0) && !usb_role_wanted(1, 5, 6, 0) && !usb_role_wanted(1, 1, 6, 0) &&
           !usb_role_wanted(1, -1, -1, 0) && !usb_role_wanted(-1, 1, 1, 0) && !usb_role_wanted(0, 1, 1, 1) && !usb_role_wanted(-1, 1, 1, 1));
    unsigned ms = 0; while (!usb_role_step(&s, RoleDevice, 100)) ms += 100;
    assert(ms >= RoleSettleMs && s.role == RoleDevice);
    assert(usb_role_step(&s, RoleNone, 1) && s.role == RoleNone);           /* leaving is immediate */
    for (int i = 0; i < 100; ++i) {assert(!usb_role_step(&s, RoleDevice, 1000)); assert(!usb_role_step(&s, RoleDevice, 1000)); usb_role_step(&s, RoleNone, 10);}
    assert(s.role == RoleNone && s.changes == 2);                            /* a flapping report never connects */
    puts("role: only a computer's port, settled; chargers and unknown ports never");
}
int main(void)
{
    mem = aligned_alloc(4096, UgBytes);
    test_survey(); test_hw(); test_smmu(); test_gadget(); test_events(); test_random(); test_role();
    free(mem);
    puts("PASS usb");
    return 0;
}
