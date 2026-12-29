// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which parts of the display hardware run while the screen is on and off. Read only: nothing here writes a register.
// Offsets: DISP_CC 0xaf00000 from the vendor kernel's dispcc-volcano.c (branch registers; bit 31 = clock off, bit 0 = enabled), its two
// power switches (GDSC) at 0x9000 and 0xb000 from mainline's dispcc-milos.c, the same block (bit 31 = powered); interface 1 (DSI) at
// 0xae36000 as in AmethystDpuProbe.h; DSI0 as in AmethystPanel.cpp. The display and DSI registers answer only while the power switch is
// on and the AHB and MDP clocks run, so those are looked at first. No kernel calls: scripts/check-display-audit.c runs it on a fake register file.
#pragma once
#include <stdint.h>

#define AMETHYST_AUDIT_CLOCKS 14u
#define AMETHYST_AUDIT_GDSC 0x9000u
#define AMETHYST_AUDIT_GDSC2 0xb000u
#define AMETHYST_AUDIT_OFF (1u << 31)
// Interface 1, relative to its base: timing engine on, frame count, status.
#define AMETHYST_AUDIT_TIMING 0x000u
#define AMETHYST_AUDIT_FRAMES 0x0acu
#define AMETHYST_AUDIT_STATUS 0x26cu
// DSI0: control, clock control, clock status.
#define AMETHYST_AUDIT_DSI_CTRL 0x004u
#define AMETHYST_AUDIT_DSI_CLK 0x11cu
#define AMETHYST_AUDIT_DSI_CLKST 0x120u

// Bit n of the running mask, in this order: mdp, mdp1, lut, lut1, vsync, vsync1, pclk, byte, byte intf, esc, ahb, ahb1, non-gdsc ahb, accu.
static const uint16_t amethyst_audit_clock[AMETHYST_AUDIT_CLOCKS] = {0x8008, 0xa004, 0x8014, 0xa010, 0x8020, 0xa01c, 0x8004, 0x8024, 0x8028,
                                                                      0x802c, 0x804c, 0xa020, 0xc004, 0xe050};

struct amethyst_audit {
    uint32_t taken, screen_off, seconds;      // taken: 0 empty, 1 clocks only (the display block does not answer), 2 everything
    uint32_t running, enabled;                // clock masks
    uint32_t gdsc, gdsc2, mdp_rcg, pll_mode;  // raw
    uint32_t timing, status, frames, dsi_ctrl, dsi_clk, dsi_clkst;
};

typedef uint32_t (*amethyst_audit_read)(void *context, uint32_t block, uint32_t offset);   // block: 0 DISP_CC, 1 interface 1, 2 DSI0

static inline void amethyst_audit_take(struct amethyst_audit *a, amethyst_audit_read read, void *context) {
    a->running = a->enabled = 0;
    for (uint32_t i = 0; i < AMETHYST_AUDIT_CLOCKS; ++i) {
        const uint32_t v = read(context, 0, amethyst_audit_clock[i]);
        if (!(v & AMETHYST_AUDIT_OFF)) a->running |= 1u << i;
        if (v & 1u) a->enabled |= 1u << i;
    }
    a->gdsc = read(context, 0, AMETHYST_AUDIT_GDSC);
    a->gdsc2 = read(context, 0, AMETHYST_AUDIT_GDSC2);
    a->mdp_rcg = read(context, 0, 0x806c);    // disp_cc_mdss_mdp_clk_src's CFG (source and divider)
    a->pll_mode = read(context, 0, 0x0);
    a->timing = a->status = a->frames = a->dsi_ctrl = a->dsi_clk = a->dsi_clkst = 0;
    if (!(a->gdsc & (1u << 31)) || (a->running & (1u << 0 | 1u << 10)) != (1u << 0 | 1u << 10)) {a->taken = 1; return;}
    a->timing = read(context, 1, AMETHYST_AUDIT_TIMING);
    a->status = read(context, 1, AMETHYST_AUDIT_STATUS);
    a->frames = read(context, 1, AMETHYST_AUDIT_FRAMES);
    a->dsi_ctrl = read(context, 2, AMETHYST_AUDIT_DSI_CTRL);
    a->dsi_clk = read(context, 2, AMETHYST_AUDIT_DSI_CLK);
    a->dsi_clkst = read(context, 2, AMETHYST_AUDIT_DSI_CLKST);
    a->taken = 2;
}

// Stops the display's branch clocks with the screen off and starts them again: never the AHB clocks (registers), the ACCU clock or the
// power switch. Off in this order, on in the reverse one: pclk, byte interface, byte, escape, vsync 1, vsync, lut 1, lut, mdp 1, mdp.
static const uint16_t amethyst_gate_clock[10] = {0x8004, 0x8028, 0x8024, 0x802c, 0xa01c, 0x8020, 0xa010, 0x8014, 0xa004, 0x8008};
struct amethyst_gate {
    void *context;
    uint32_t (*read)(void *context, uint32_t offset);
    void (*write)(void *context, uint32_t offset, uint32_t value);
    void (*wait)(void *context, uint32_t us);
};
static inline int amethyst_gate_set(const struct amethyst_gate *g, uint32_t offset, int on) {
    const uint32_t v = g->read(g->context, offset);
    g->write(g->context, offset, on ? v | 1u : v & ~1u);
    for (uint32_t i = 0; i < 500; ++i) {
        if (!(g->read(g->context, offset) & AMETHYST_AUDIT_OFF) == !!on) return 1;
        g->wait(g->context, 10);
    }
    return 0;
}
// Starts the clocks in mask. Returns those that did not start.
static inline uint32_t amethyst_gate_on(const struct amethyst_gate *g, uint32_t mask) {
    uint32_t failed = 0;
    for (uint32_t i = 10; i-- > 0;) if (mask >> i & 1u && !amethyst_gate_set(g, amethyst_gate_clock[i], 1)) failed |= 1u << i;
    return failed;
}
// Stops the clocks that are enabled. Returns the mask it stopped; 0 when one refused, after starting the others again.
static inline uint32_t amethyst_gate_off(const struct amethyst_gate *g) {
    uint32_t mask = 0;
    for (uint32_t i = 0; i < 10; ++i) {
        if (!(g->read(g->context, amethyst_gate_clock[i]) & 1u)) continue;
        mask |= 1u << i;
        if (!amethyst_gate_set(g, amethyst_gate_clock[i], 0)) {(void)amethyst_gate_on(g, mask); return 0;}
    }
    return mask;
}
