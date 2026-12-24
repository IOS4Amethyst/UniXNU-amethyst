/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "UsbHw.h"

static const uint32_t gcc_writable[] = {GccBcr, GccGdsc, GccMaster, GccSleep, GccMock, GccMasterCmd, GccMasterCfg, GccMockCmd, GccMockCfg,
                                        GccCfgNoc, GccAggre, GccPhyBcr};
int usb_hw_may_write(enum usb_block block, uint32_t offset)
{
    if (offset & 3) return 0;
    if (block == UsbGcc) {
        for (unsigned i = 0; i < sizeof gcc_writable / sizeof gcc_writable[0]; ++i)
            if (gcc_writable[i] == offset) return 1;
        return 0;
    }
    if (block == UsbCtl) return (offset >= 0xc100 && offset < 0xd800) || offset == QsGeneral || offset == QsHsPhy || offset == QsSsPhy;
    if (block == UsbPhy) return offset < 0x154;
    return 0;   /* the debugger block is only read */
}
int usb_rpt_may_write(uint8_t reg)
{
    return reg == 0x46 || (reg >= 0x50 && reg <= 0x5b) || reg == 0xe8 || reg == 0xed;
}
static uint32_t rd(const struct usb_io *io, enum usb_block b, uint32_t o) {return io->rd(io->ctx, b, o);}
static void wr(const struct usb_io *io, enum usb_block b, uint32_t o, uint32_t v)
{
    if (usb_hw_may_write(b, o)) io->wr(io->ctx, b, o, v);
}
static void rmw(const struct usb_io *io, enum usb_block b, uint32_t o, uint32_t mask, uint32_t value)
{
    wr(io, b, o, (rd(io, b, o) & ~mask) | (value & mask));
}
static int wait_bits(const struct usb_io *io, enum usb_block b, uint32_t o, uint32_t mask, uint32_t want, uint32_t tries, uint32_t us)
{
    while (tries--) {
        if ((rd(io, b, o) & mask) == want) return 0;
        io->delay_us(io->ctx, us);
    }
    return -1;
}
/* The controller answers only with its domain on, out of reset, and the bus and core clocks running: otherwise a read hangs the bus. */
int usb_hw_powered(const struct usb_io *io)
{
    if (!(rd(io, UsbGcc, GccGdsc) & GDSC_PWR_ON) || (rd(io, UsbGcc, GccBcr) & 1)) return 0;
    const uint32_t clocks[] = {GccMaster, GccCfgNoc};
    for (unsigned i = 0; i < 2; ++i)
        if ((rd(io, UsbGcc, clocks[i]) & (GCC_CBCR_ON | GCC_CBCR_OFF_STATUS)) != GCC_CBCR_ON) return 0;
    return 1;
}
static int known_id(uint32_t id)
{
    return id >> 16 == 0x5533 || id >> 16 == 0x3331 || id >> 16 == 0x3332;   /* "U3", "31", "32": DWC3, DWC3.1, DWC3.2 */
}
void usb_hw_survey(const struct usb_io *io, const struct smmu_io *smmu, struct usb_survey *s)
{
    static const uint8_t regs[4] = {0x08, 0x46, 0x51, 0x5b};
    *s = (struct usb_survey) {0};
    s->gdsc = rd(io, UsbGcc, GccGdsc); s->bcr = rd(io, UsbGcc, GccBcr); s->phy_bcr = rd(io, UsbGcc, GccPhyBcr);
    s->master = rd(io, UsbGcc, GccMaster); s->sleep = rd(io, UsbGcc, GccSleep); s->mock = rd(io, UsbGcc, GccMock);
    s->noc = rd(io, UsbGcc, GccCfgNoc); s->aggre = rd(io, UsbGcc, GccAggre);
    s->master_cfg = rd(io, UsbGcc, GccMasterCfg); s->mock_cfg = rd(io, UsbGcc, GccMockCfg);
    s->powered = (uint32_t)usb_hw_powered(io);
    if (s->powered) {
        s->id = rd(io, UsbCtl, 0xc120); s->gctl = rd(io, UsbCtl, 0xc110); s->dcfg = rd(io, UsbCtl, 0xc700);
        s->dctl = rd(io, UsbCtl, 0xc704); s->dsts = rd(io, UsbCtl, 0xc70c); s->phycfg = rd(io, UsbCtl, 0xc200);
        s->txfifo1 = rd(io, UsbCtl, 0xc304); s->general = rd(io, UsbCtl, QsGeneral); s->hsphy = rd(io, UsbCtl, QsHsPhy);
        s->eud = rd(io, UsbEud, 0);
        if (!(s->phy_bcr & 1)) {s->phy_common0 = rd(io, UsbPhy, 0x54); s->phy_cfg2 = rd(io, UsbPhy, 0x5c);}
    }
    s->smmu_slot = 0xffffffffu;
    if (smmu) {
        uint32_t count = smmu->rd(smmu->ctx, 0x20) & 255;
        if (count > 128) count = 128;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t smr = smmu->rd(smmu->ctx, 0x800 + 4 * i);
            if (!(smr >> 31) || ((smr ^ USB_SID) & 0xffff & ~((smr >> 16) & 0x7fff))) continue;
            if (!s->smmu_matches++) {s->smmu_slot = i; s->smr = smr; s->s2cr = smmu->rd(smmu->ctx, 0xc00 + 4 * i);}
        }
    }
    for (unsigned i = 0; i < 4 && !s->rpt_rc; ++i) s->rpt_rc = io->rpt_rd(io->ctx, regs[i], &s->rpt[i]);
}

/* Whatever the boot loader left running must stop its DMA before the reset. */
static int quiesce(const struct usb_io *io)
{
    if (!usb_hw_powered(io)) return 0;
    if (!known_id(rd(io, UsbCtl, 0xc120))) return UsbErrId;
    if (((rd(io, UsbCtl, 0xc110) >> 12) & 3) == 1) {   /* host: only a halted xHCI may be reset (USBSTS.HCHalted) */
        const uint32_t op = rd(io, UsbCtl, 0) & 0xff;
        return rd(io, UsbCtl, op + 4) & 1 ? 0 : UsbErrHostBusy;
    }
    if (rd(io, UsbCtl, 0xc704) >> 31) wr(io, UsbCtl, 0xc704, rd(io, UsbCtl, 0xc704) & 0x7fffffffu);
    for (unsigned n = 0; n < 500; ++n) {
        if (rd(io, UsbCtl, 0xc70c) & (1u << 22)) return 0;      /* DSTS.DEVCTRLHLT */
        const uint32_t pending = rd(io, UsbCtl, 0xc40c) & 0xfffc;
        if (pending) wr(io, UsbCtl, 0xc40c, pending);          /* it does not halt with events left unacknowledged */
        io->delay_us(io->ctx, 100);
    }
    return UsbErrHalt;
}
static int set_rcg(const struct usb_io *io, uint32_t cmd, uint32_t cfg_reg, uint32_t cfg)
{
    if ((rd(io, UsbGcc, cfg_reg) & 0x371f) == cfg) return 0;
    rmw(io, UsbGcc, cfg_reg, 0x371f, cfg);
    rmw(io, UsbGcc, cmd, RCG_UPDATE, RCG_UPDATE);
    return wait_bits(io, UsbGcc, cmd, RCG_UPDATE, 0, 500, 1) ? UsbErrRcg : 0;
}
static const uint32_t branches[5] = {GccCfgNoc, GccAggre, GccMaster, GccMock, GccSleep};
int usb_hw_core_on(const struct usb_io *io, uint32_t *id)
{
    *id = 0;
    int rc = quiesce(io);
    if (rc) return rc;
    /* the domain first: a branch clock inside it cannot start without it */
    rmw(io, UsbGcc, GccGdsc, GDSC_COLLAPSE, 0);
    if (wait_bits(io, UsbGcc, GccGdsc, GDSC_PWR_ON, GDSC_PWR_ON, 200, 10)) return UsbErrGdsc;
    /* DM:4495-4520: clocks off, reset 1 ms, 10 ms to settle */
    for (unsigned i = 5; i--;) rmw(io, UsbGcc, branches[i], GCC_CBCR_ON, 0);
    rmw(io, UsbGcc, GccBcr, 1, 1);
    io->delay_us(io->ctx, 1000);
    rmw(io, UsbGcc, GccBcr, 1, 0);
    io->delay_us(io->ctx, 10000);
    if ((rc = set_rcg(io, GccMasterCmd, GccMasterCfg, USB_MASTER_CFG)) != 0) return rc;
    if ((rc = set_rcg(io, GccMockCmd, GccMockCfg, 0)) != 0) return rc;   /* the crystal, GV gcc_usb30_prim_mock_utmi_clk_src */
    for (unsigned i = 0; i < 5; ++i) {
        rmw(io, UsbGcc, branches[i], GCC_CBCR_ON, GCC_CBCR_ON);
        if (wait_bits(io, UsbGcc, branches[i], GCC_CBCR_OFF_STATUS, 0, 500, 1)) return UsbErrClock;
    }
    *id = rd(io, UsbCtl, 0xc120);
    if (!known_id(*id)) return UsbErrId;
    /* No USB 3 lanes are used: the PHY's UTMI clock drives the pipe side (DM:3265-3300 dwc3_msm_switch_utmi) */
    rmw(io, UsbCtl, QsGeneral, QS_CLK_DIS, QS_CLK_DIS);
    io->delay_us(io->ctx, 5);
    rmw(io, UsbCtl, QsGeneral, QS_UTMI_SEL | QS_PHYSTATUS_SW, QS_UTMI_SEL | QS_PHYSTATUS_SW);
    io->delay_us(io->ctx, 5);
    rmw(io, UsbCtl, QsGeneral, QS_CLK_DIS, 0);
    return 0;
}

/* AM:430-460 qcom,param-override-seq (the same table for device and host) */
static const uint8_t repeater_tune[12] = {0x00, 0x0e, 0x01, 0x07, 0x01, 0x03, 0x00, 0x07, 0x02, 0x03, 0x01, 0x02};
static int rpt_wr(const struct usb_io *io, uint8_t reg, uint8_t value)
{
    return usb_rpt_may_write(reg) ? io->rpt_wr(io->ctx, reg, value) : -1;
}
static int rpt_rmw(const struct usb_io *io, uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t v = 0;
    if (io->rpt_rd(io->ctx, reg, &v)) return -1;
    return rpt_wr(io, reg, (uint8_t)((v & ~mask) | (value & mask)));
}
static int repeater_on(const struct usb_io *io)
{
    if (rpt_rmw(io, 0x46, 0x80, 0x80)) return UsbErrRptBus;
    for (unsigned i = 0; i < 12; ++i)
        if (rpt_wr(io, (uint8_t)(0x50 + i), repeater_tune[i])) return UsbErrRptBus;
    if (rpt_rmw(io, 0xe8, 0x40, 0) || rpt_rmw(io, 0xed, 0x40, 0)) return UsbErrRptBus;   /* device mode clears the host workaround */
    for (unsigned n = 0; n < 50; ++n) {
        uint8_t status = 0;
        if (io->rpt_rd(io->ctx, 0x08, &status)) return UsbErrRptBus;
        if (status & 0x80) return 0;
        io->delay_us(io->ctx, 20);
    }
    return UsbErrRptStatus;   /* also what a missing supply (L7B 1.8 V, L17B 3.1 V) looks like: this code votes for none */
}
int usb_hw_phy_on(const struct usb_io *io)
{
    if (rd(io, UsbEud, 0) & 1) return UsbErrEud;   /* the embedded debugger owns the PHY (PH is_eud_debug_mode_active) */
    int rc = repeater_on(io);
    if (rc) return rc;
    rmw(io, UsbGcc, GccPhyBcr, 1, 1);
    io->delay_us(io->ctx, 150);
    rmw(io, UsbGcc, GccPhyBcr, 1, 0);
    io->delay_us(io->ctx, 10);
    /* {register, mask, value}; PH msm_eusb2_phy_init. The board's override <0x00 0x58> is the 0x58 row's final value. */
    static const struct {uint8_t reg, mask, value;} init[] = {
        {0x94, 0x02, 0x02}, {0x50, 0x02, 0x02}, {0, 0, 0}, {0x54, 0x09, 0x09},
        /* APB logic reset is register 0x130, written below */
        {0x98, 0x40, 0x00}, {0xb8, 0x01, 0x01},
        /* 19.2 MHz reference (clk-rpmh: milos bi_tcxo is the 76.8 MHz crystal / 4) */
        {0x54, 0x70, 0x00}, {0x5c, 0xff, 0x90}, {0x60, 0x0f, 0x01}, {0x60, 0xf0, 0x00},
        {0x58, 0xfe, 0x02}, {0x68, 0xfc, 0x20}, {0x68, 0x03, 0x01}, {0x6c, 0x1f, 0x10}, {0x70, 0x07, 0x00}, {0x6c, 0xc0, 0x40},
        {0x64, 0x10, 0x10}, {0x58, 0xff, 0x00}, {0x64, 0x0c, 0x0c}, {0x3c, 0x01, 0x01}, {0x54, 0x02, 0x02}, {0x54, 0x04, 0x00},
        {0x50, 0x02, 0x00}, {0x64, 0x08, 0x00}, {0x94, 0x02, 0x00}};
    for (unsigned i = 0; i < sizeof init / sizeof init[0]; ++i) {
        if (!init[i].mask) {io->delay_us(io->ctx, 10); continue;}
        rmw(io, UsbPhy, init[i].reg, init[i].mask, init[i].value);
        if ((rd(io, UsbPhy, init[i].reg) & init[i].mask) != init[i].value) return UsbErrPhy;
        if (init[i].reg == 0x54 && init[i].mask == 0x09) rmw(io, UsbPhy, 0x130, 4, 4);
    }
    io->delay_us(io->ctx, 100);
    return 0;
}
void usb_hw_phy_off(const struct usb_io *io)
{
    rmw(io, UsbGcc, GccPhyBcr, 1, 1);
    (void)rpt_rmw(io, 0x46, 0x80, 0);
}
void usb_hw_session(const struct usb_io *io, int valid)
{
    const uint32_t bits = QS_VBUS_VALID | QS_SESSVLD_SEL;
    rmw(io, UsbCtl, QsHsPhy, bits, valid ? bits : 0);
}

/* The planner refuses a stream that some other bank holds; hide that one slot from it, then reuse the slot. */
struct hidden {const struct smmu_io *io; uint32_t slot;};
static uint32_t hidden_rd(void *ctx, unsigned offset)
{
    const struct hidden *h = (const struct hidden *)ctx;
    return offset == 0x800 + 4 * h->slot ? 0 : h->io->rd(h->io->ctx, offset);
}
static void hidden_wr(void *ctx, unsigned offset, uint32_t value)
{
    const struct hidden *h = (const struct hidden *)ctx;
    h->io->wr(h->io->ctx, offset, value);
}
const char *usb_smmu_attach(const struct smmu_io *io, uint64_t pa, uint64_t bytes, int takeover, uint32_t *slot, uint32_t *old_s2cr)
{
    *old_s2cr = 0xffffffffu;
    struct smmu_plan plan = smmu_plan_bypass(io, USB_SID, pa, bytes);
    if (plan.error && plan.slot != 0xffffffffu) {
        uint32_t matches = 0, found = 0, count = io->rd(io->ctx, 0x20) & 255;
        if (count > 128) count = 128;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t smr = io->rd(io->ctx, 0x800 + 4 * i);
            if ((smr >> 31) && !((smr ^ USB_SID) & 0xffff & ~((smr >> 16) & 0x7fff))) {++matches; found = i;}
        }
        if (matches != 1 || io->rd(io->ctx, 0x800 + 4 * found) != (0x80000000u | USB_SID)) return plan.error;
        *slot = found; *old_s2cr = io->rd(io->ctx, 0xc00 + 4 * found);
        if (!takeover) return "stream held by another mapping";
        struct hidden h = {io, found};
        const struct smmu_io masked = {&h, hidden_rd, hidden_wr};
        plan = smmu_plan_bypass(&masked, USB_SID, pa, bytes);
        if (plan.error) return plan.error;
        plan.slot = found;
    }
    *slot = plan.slot;
    return smmu_configure_bypass(io, &plan, USB_SID);
}
