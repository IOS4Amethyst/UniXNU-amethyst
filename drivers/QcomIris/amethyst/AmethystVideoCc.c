/* SPDX-License-Identifier: GPL-2.0-only */
#include "AmethystVideoCc.h"

/* From marble (SM7475) MarbleVideoCc.c; every offset below is SM7635's: gcc-volcano.c:3193-3206 (AXI0), :3388 (ARES bit 2), :3464-3465
 * (AHB and XO kept on), and videocc-volcano.c lines given per entry (vendor kernel, drivers/clk/qcom). There is no PLL1. */
enum {
    GccVideoAhbCbcr = 0x32004,
    GccVideoAxi0Cbcr = 0x32018,
    GccVideoXoCbcr = 0x32024,
};
enum {
    Pll0 = 0x0000,          /* video_cc_pll0, Lucid OLE (:64) */
    Mvs0Rcg = 0x8000,       /* video_cc_mvs0_clk_src (:154) */
    Mvs0cGdscr = 0x804c,    /* video_cc_mvs0c_gdsc (mainline videocc-milos.c) */
    Mvs0cCbcr = 0x8064,     /* video_cc_mvs0c_clk (:293), ARES bit 2 (:347) */
    Mvs0cDiv = 0x8070,      /* video_cc_mvs0c_div2_div_clk_src (:238) */
    Mvs0Gdscr = 0x80a4,     /* video_cc_mvs0_gdsc (mainline videocc-milos.c) */
    Mvs0Cbcr = 0x80b8,      /* video_cc_mvs0_clk (:253), voted, hardware gated */
    Mvs0Div = 0x80c4,       /* video_cc_mvs0_div_clk_src (:223) */
    AhbCbcr = 0x80f4,       /* kept on (:400) */
    XoCbcr = 0x8124,        /* kept on (:402) */
    SleepCbcr = 0x8140,     /* kept on (:401) */
};
/* clk-alpha-pll, Lucid OLE layout (qcom,sm8475-videocc) */
enum {
    PllMode = 0x00, PllOpmode = 0x04, PllLVal = 0x10, PllAlpha = 0x14, PllUserCtl = 0x18, PllUserCtlU = 0x1c,
    PllConfigCtl = 0x20, PllConfigCtlU = 0x24, PllConfigCtlU1 = 0x28, PllTestCtl = 0x2c, PllTestCtlU = 0x30,
    PllTestCtlU1 = 0x34, PllTestCtlU2 = 0x38,
};
#define PLL_OUTCTRL (1u << 0)
#define PLL_RESET_N (1u << 2)
#define PLL_LOCK_DET (1u << 31)
#define PLL_STANDBY 0u
#define PLL_RUN 1u
#define PLL_OUT_MASK 7u
#define LUCID_EVO_ENABLE_VOTE_RUN (1u << 25)
#define TRION_PLL_CAL_VAL 0x44u
#define LUCID_EVO_PLL_CAL_L_VAL_SHIFT 16
#define LUCID_OLE_PLL_RINGOSC_CAL_L_VAL_SHIFT 24
/* clk-rcg2 */
#define RCG_CMD_UPDATE (1u << 0)
#define RCG_CMD_ROOT_EN (1u << 1)
#define RCG_CMD_ROOT_OFF (1u << 31)
#define RCG_CFG 0x4u
#define RCG_CFG_SRC_SEL_SHIFT 8
#define RCG_CFG_MASK (0x1fu | (7u << 8) | (3u << 12) | (1u << 20))
/* clk-branch */
#define CBCR_ENABLE (1u << 0)
#define CBCR_HWCG (1u << 1)
#define CBCR_ARES (1u << 2)
#define CBCR_CLK_OFF (1u << 31)
/* gdsc */
#define GDSC_SW_COLLAPSE (1u << 0)
#define GDSC_HW_CONTROL (1u << 1)
#define GDSC_SW_OVERRIDE (1u << 2)
#define GDSC_RETAIN_FF_ENABLE (1u << 11)
#define GDSC_WAIT_MASK ((0xfu << 20) | (0xfu << 16) | (0xfu << 12))
#define GDSC_CFG 0x4u
#define GDSC_POWER_UP_COMPLETE (1u << 16)
#define GDSC_POWER_DOWN_COMPLETE (1u << 15)
#define GDSC_POLL_US 2000u

#define XO_HZ 19200000u

static uint32_t rd(const struct amethyst_video_cc_io *io, enum amethyst_video_cc_window w, uint32_t offset)
{
    return io->read(io->context, w, offset);
}
static void wr(const struct amethyst_video_cc_io *io, enum amethyst_video_cc_window w, uint32_t offset, uint32_t value)
{
    io->write(io->context, w, offset, value);
}
static void update(const struct amethyst_video_cc_io *io, enum amethyst_video_cc_window w, uint32_t offset, uint32_t mask, uint32_t value)
{
    wr(io, w, offset, (rd(io, w, offset) & ~mask) | (value & mask));
}
static bool fail(struct amethyst_video_cc_state *s, enum amethyst_video_cc_step step, uint32_t value)
{
    s->failed_step = (uint32_t)step;
    s->failed_value = value;
    return false;
}

/* ftbl_video_cc_mvs0_clk_src (videocc-volcano.c): PLL0 direct; the /3 divider gives 240, 338, 366 and 444 MHz, the stock table's rates
 * (msm_vidc_volcano.c:6052). The 1656 MHz entry (552 MHz) is not in that table and is left out. */
static const uint32_t mvs0_rates[] = {720000000u, 1014000000u, 1098000000u, 1332000000u};
bool amethyst_video_cc_mvs0_rate_supported(uint32_t hz)
{
    for (unsigned i = 0; i < sizeof mvs0_rates / sizeof mvs0_rates[0]; ++i)
        if (mvs0_rates[i] == hz) return true;
    return false;
}

struct pll_config {
    uint32_t l, alpha, config_ctl, config_ctl_hi, config_ctl_hi1, test_ctl, test_ctl_hi, test_ctl_hi1, test_ctl_hi2,
        user_ctl, user_ctl_hi;
};
/* video_cc_pll0_config, :48-61 (videocc-volcano.c) */
static struct pll_config pll_config(uint32_t hz)
{
    const uint64_t l = hz / XO_HZ, rest = hz % XO_HZ;
    struct pll_config c = {(uint32_t)l, (uint32_t)((rest << 16) / XO_HZ), 0x20485699, 0x00182261, 0x82aa299c, 0x00000000,
                           0x00000003, 0x00009000, 0x00000034, 0x00000000, 0x00000005};
    return c;
}

static void pll_configure(const struct amethyst_video_cc_io *io, uint32_t pll, const struct pll_config *c)
{
    const uint32_t lval = c->l | TRION_PLL_CAL_VAL << LUCID_EVO_PLL_CAL_L_VAL_SHIFT | TRION_PLL_CAL_VAL << LUCID_OLE_PLL_RINGOSC_CAL_L_VAL_SHIFT;
    const struct {uint32_t offset, value;} writes[] = {
        {PllLVal, lval}, {PllAlpha, c->alpha}, {PllConfigCtl, c->config_ctl}, {PllConfigCtlU, c->config_ctl_hi},
        {PllConfigCtlU1, c->config_ctl_hi1}, {PllUserCtl, c->user_ctl}, {PllUserCtlU, c->user_ctl_hi}, {PllTestCtl, c->test_ctl},
        {PllTestCtlU, c->test_ctl_hi}, {PllTestCtlU1, c->test_ctl_hi1}, {PllTestCtlU2, c->test_ctl_hi2},
    };
    for (unsigned i = 0; i < sizeof writes / sizeof writes[0]; ++i)
        if (writes[i].value) wr(io, AmethystVideoCc, pll + writes[i].offset, writes[i].value);
    update(io, AmethystVideoCc, pll + PllMode, PLL_OUTCTRL, 0);
    wr(io, AmethystVideoCc, pll + PllOpmode, PLL_STANDBY);
    update(io, AmethystVideoCc, pll + PllMode, PLL_RESET_N, PLL_RESET_N);
}

static bool pll_enabled(const struct amethyst_video_cc_io *io, uint32_t pll)
{
    return (rd(io, AmethystVideoCc, pll + PllOpmode) & PLL_RUN) && (rd(io, AmethystVideoCc, pll + PllMode) & PLL_OUTCTRL);
}

static bool pll_wait_lock(const struct amethyst_video_cc_io *io, uint32_t pll)
{
    for (unsigned i = 0; i < 1500; ++i) {
        if (rd(io, AmethystVideoCc, pll + PllMode) & PLL_LOCK_DET) return true;
        io->delay_us(io->context, 1);
    }
    return (rd(io, AmethystVideoCc, pll + PllMode) & PLL_LOCK_DET) != 0;
}

static bool pll_enable(const struct amethyst_video_cc_io *io, uint32_t pll)
{
    if (rd(io, AmethystVideoCc, pll + PllUserCtl) & LUCID_EVO_ENABLE_VOTE_RUN) return false;
    if (pll_enabled(io, pll)) return true;
    update(io, AmethystVideoCc, pll + PllMode, PLL_RESET_N, PLL_RESET_N);
    wr(io, AmethystVideoCc, pll + PllOpmode, PLL_RUN);
    if (!pll_wait_lock(io, pll)) return false;
    update(io, AmethystVideoCc, pll + PllUserCtl, PLL_OUT_MASK, PLL_OUT_MASK);
    update(io, AmethystVideoCc, pll + PllMode, PLL_OUTCTRL, PLL_OUTCTRL);
    return true;
}

static void pll_disable(const struct amethyst_video_cc_io *io, uint32_t pll)
{
    if (rd(io, AmethystVideoCc, pll + PllUserCtl) & LUCID_EVO_ENABLE_VOTE_RUN) return;
    update(io, AmethystVideoCc, pll + PllMode, PLL_OUTCTRL, 0);
    io->delay_us(io->context, 1);
    update(io, AmethystVideoCc, pll + PllUserCtl, PLL_OUT_MASK, 0);
    wr(io, AmethystVideoCc, pll + PllOpmode, PLL_STANDBY);
}

static bool rcg_wait(const struct amethyst_video_cc_io *io, uint32_t rcg, uint32_t mask, uint32_t value)
{
    for (unsigned i = 0; i < 500; ++i) {
        if ((rd(io, AmethystVideoCc, rcg) & mask) == value) return true;
        io->delay_us(io->context, 1);
    }
    return (rd(io, AmethystVideoCc, rcg) & mask) == value;
}

static bool rcg_shared_set(const struct amethyst_video_cc_io *io, uint32_t rcg, uint32_t cfg)
{
    update(io, AmethystVideoCc, rcg, RCG_CMD_ROOT_EN, RCG_CMD_ROOT_EN);
    bool ok = rcg_wait(io, rcg, RCG_CMD_ROOT_OFF, 0);
    if (ok) {
        update(io, AmethystVideoCc, rcg + RCG_CFG, RCG_CFG_MASK, cfg);
        update(io, AmethystVideoCc, rcg, RCG_CMD_UPDATE, RCG_CMD_UPDATE);
        ok = rcg_wait(io, rcg, RCG_CMD_UPDATE, 0);
    }
    update(io, AmethystVideoCc, rcg, RCG_CMD_ROOT_EN, 0);
    return ok;
}

static bool rcg_configure(const struct amethyst_video_cc_io *io, uint32_t rcg, uint32_t source, uint32_t pre_div)
{
    return rcg_shared_set(io, rcg, source << RCG_CFG_SRC_SEL_SHIFT | (2 * pre_div - 1));
}

static void rcg_park(const struct amethyst_video_cc_io *io, uint32_t rcg)
{
    rcg_shared_set(io, rcg, 0);
}

static bool branch(const struct amethyst_video_cc_io *io, enum amethyst_video_cc_window w, uint32_t cbcr, bool on, bool skip, bool hwcg)
{
    update(io, w, cbcr, CBCR_ENABLE, on ? CBCR_ENABLE : 0);
    if (skip || (hwcg && (rd(io, w, cbcr) & CBCR_HWCG))) return true;
    for (unsigned i = 0; i < 200; ++i) {
        const bool off = (rd(io, w, cbcr) & CBCR_CLK_OFF) != 0;
        if (off != on) return true;
        io->delay_us(io->context, 1);
    }
    return false;
}

static void ares_pulse(const struct amethyst_video_cc_io *io, enum amethyst_video_cc_window w, uint32_t cbcr, unsigned us)
{
    update(io, w, cbcr, CBCR_ARES, CBCR_ARES);
    io->delay_us(io->context, us);
    update(io, w, cbcr, CBCR_ARES, 0);
    io->delay_us(io->context, us);
}

static void gdsc_init(const struct amethyst_video_cc_io *io, uint32_t gdscr)
{
    update(io, AmethystVideoCc, gdscr, GDSC_HW_CONTROL | GDSC_SW_OVERRIDE | GDSC_WAIT_MASK, 2u << 20 | 2u << 16 | 6u << 12);
}

static bool gdsc_poll(const struct amethyst_video_cc_io *io, uint32_t gdscr, bool on)
{
    const uint32_t bit = on ? GDSC_POWER_UP_COMPLETE : GDSC_POWER_DOWN_COMPLETE;
    for (unsigned i = 0; i < GDSC_POLL_US; ++i) {
        if (rd(io, AmethystVideoCc, gdscr + GDSC_CFG) & bit) return true;
        io->delay_us(io->context, 1);
    }
    return (rd(io, AmethystVideoCc, gdscr + GDSC_CFG) & bit) != 0;
}

static bool gdsc_on(const struct amethyst_video_cc_io *io, uint32_t gdscr)
{
    update(io, AmethystVideoCc, gdscr, GDSC_SW_COLLAPSE, 0);
    if (!gdsc_poll(io, gdscr, true)) return false;
    io->delay_us(io->context, 1);
    update(io, AmethystVideoCc, gdscr, GDSC_RETAIN_FF_ENABLE, GDSC_RETAIN_FF_ENABLE);
    return true;
}

static bool gdsc_off(const struct amethyst_video_cc_io *io, uint32_t gdscr)
{
    update(io, AmethystVideoCc, gdscr, GDSC_SW_COLLAPSE, GDSC_SW_COLLAPSE);
    return gdsc_poll(io, gdscr, false);
}

bool amethyst_video_cc_configure(const struct amethyst_video_cc_io *io, struct amethyst_video_cc_state *s, uint32_t mvs0_hz)
{
    if (!io || !s || !amethyst_video_cc_mvs0_rate_supported(mvs0_hz)) return false;
    if (s->configured) return s->mvs0_hz == mvs0_hz;
    s->failed_step = AmethystVideoStepNone;
    update(io, AmethystVideoGcc, GccVideoAhbCbcr, CBCR_ENABLE, CBCR_ENABLE);
    update(io, AmethystVideoGcc, GccVideoXoCbcr, CBCR_ENABLE, CBCR_ENABLE);
    io->delay_us(io->context, 10);
    /* A PLL that already runs belongs to someone else (the boot loader): reported, not reprogrammed. */
    if (pll_enabled(io, Pll0)) return fail(s, AmethystVideoStepPll0Busy, rd(io, AmethystVideoCc, Pll0 + PllMode));
    const struct pll_config p0 = pll_config(mvs0_hz);
    pll_configure(io, Pll0, &p0);
    update(io, AmethystVideoCc, AhbCbcr, CBCR_ENABLE, CBCR_ENABLE);
    update(io, AmethystVideoCc, XoCbcr, CBCR_ENABLE, CBCR_ENABLE);
    update(io, AmethystVideoCc, SleepCbcr, CBCR_ENABLE, CBCR_ENABLE);
    gdsc_init(io, Mvs0cGdscr);
    gdsc_init(io, Mvs0Gdscr);
    s->mvs0_div = (rd(io, AmethystVideoCc, Mvs0Div) & 0xf) + 1;
    s->mvs0c_div = (rd(io, AmethystVideoCc, Mvs0cDiv) & 0xf) + 1;
    s->mvs0_hz = mvs0_hz;
    s->configured = true;
    return true;
}

/* A failed power-on leaves nothing on. */
static void controller_unwind(const struct amethyst_video_cc_io *io)
{
    branch(io, AmethystVideoCc, Mvs0cCbcr, false, true, false);
    branch(io, AmethystVideoGcc, GccVideoAxi0Cbcr, false, true, true);
    rcg_park(io, Mvs0Rcg);
    pll_disable(io, Pll0);
    gdsc_off(io, Mvs0cGdscr);
}

bool amethyst_video_cc_controller_on(const struct amethyst_video_cc_io *io, struct amethyst_video_cc_state *s)
{
    if (!io || !s || !s->configured) return false;
    if (s->controller_on) return true;
    if (!gdsc_on(io, Mvs0cGdscr)) {(void)fail(s, AmethystVideoStepMvs0cGdsc, rd(io, AmethystVideoCc, Mvs0cGdscr + GDSC_CFG)); controller_unwind(io); return false;}
    /* both resets of the vendor's reset_bridge (volcano-vidc.dtsi: GCC_VIDEO_AXI0_CLK_ARES, VIDEO_CC_MVS0C_CLK_ARES), 1000 us */
    ares_pulse(io, AmethystVideoGcc, GccVideoAxi0Cbcr, 1000);
    ares_pulse(io, AmethystVideoCc, Mvs0cCbcr, 1000);
    if (!branch(io, AmethystVideoGcc, GccVideoAxi0Cbcr, true, true, true))
        {(void)fail(s, AmethystVideoStepAxiClock, rd(io, AmethystVideoGcc, GccVideoAxi0Cbcr)); controller_unwind(io); return false;}
    if (!pll_enable(io, Pll0)) {(void)fail(s, AmethystVideoStepPll0Lock, rd(io, AmethystVideoCc, Pll0 + PllMode)); controller_unwind(io); return false;}
    if (!rcg_configure(io, Mvs0Rcg, 1, 1)) {(void)fail(s, AmethystVideoStepRcg, rd(io, AmethystVideoCc, Mvs0Rcg)); controller_unwind(io); return false;}
    if (!branch(io, AmethystVideoCc, Mvs0cCbcr, true, false, false))
        {(void)fail(s, AmethystVideoStepCtrlClock, rd(io, AmethystVideoCc, Mvs0cCbcr)); controller_unwind(io); return false;}
    s->controller_on = true;
    return true;
}

bool amethyst_video_cc_hardware_on(const struct amethyst_video_cc_io *io, struct amethyst_video_cc_state *s)
{
    if (!io || !s || !s->controller_on) return false;
    if (s->hardware_on) return true;
    if (!gdsc_on(io, Mvs0Gdscr)) {(void)fail(s, AmethystVideoStepMvs0Gdsc, rd(io, AmethystVideoCc, Mvs0Gdscr + GDSC_CFG)); branch(io, AmethystVideoCc, Mvs0Cbcr, false, true, true); gdsc_off(io, Mvs0Gdscr); return false;}
    if (!branch(io, AmethystVideoCc, Mvs0Cbcr, true, true, true))
        {(void)fail(s, AmethystVideoStepHwClock, rd(io, AmethystVideoCc, Mvs0Cbcr)); branch(io, AmethystVideoCc, Mvs0Cbcr, false, true, true); gdsc_off(io, Mvs0Gdscr); return false;}
    s->hardware_on = true;
    return true;
}

bool amethyst_video_cc_hardware_mode(const struct amethyst_video_cc_io *io, struct amethyst_video_cc_state *s, bool hardware)
{
    if (!io || !s || !s->hardware_on) return false;
    update(io, AmethystVideoCc, Mvs0Gdscr, GDSC_HW_CONTROL, hardware ? GDSC_HW_CONTROL : 0);
    io->delay_us(io->context, 1);
    if (!hardware && !gdsc_poll(io, Mvs0Gdscr, true)) return fail(s, AmethystVideoStepHwMode, rd(io, AmethystVideoCc, Mvs0Gdscr + GDSC_CFG));
    return true;
}

void amethyst_video_cc_hardware_off(const struct amethyst_video_cc_io *io, struct amethyst_video_cc_state *s)
{
    if (!io || !s || !s->hardware_on) return;
    amethyst_video_cc_hardware_mode(io, s, false);
    branch(io, AmethystVideoCc, Mvs0Cbcr, false, true, true);
    gdsc_off(io, Mvs0Gdscr);
    s->hardware_on = false;
}

void amethyst_video_cc_controller_off(const struct amethyst_video_cc_io *io, struct amethyst_video_cc_state *s)
{
    if (!io || !s || !s->controller_on || s->hardware_on) return;
    branch(io, AmethystVideoCc, Mvs0cCbcr, false, false, false);
    branch(io, AmethystVideoGcc, GccVideoAxi0Cbcr, false, true, true);
    rcg_park(io, Mvs0Rcg);
    pll_disable(io, Pll0);
    gdsc_off(io, Mvs0cGdscr);
    s->controller_on = false;
}
