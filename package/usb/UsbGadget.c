/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "UsbGadget.h"
#include <string.h>

enum {
    GCTL = 0xc110, GUCTL1 = 0xc11c, GUSB2PHYCFG = 0xc200, GUSB3PIPECTL = 0xc2c0, GEVNTADRLO = 0xc400, GEVNTADRHI = 0xc404,
    GEVNTSIZ = 0xc408, GEVNTCOUNT = 0xc40c, DCFG = 0xc700, DCTL = 0xc704, DEVTEN = 0xc708, DSTS = 0xc70c, DALEPENA = 0xc720,
    DEPCMDPAR2 = 0xc800, DEPCMDPAR1 = 0xc804, DEPCMDPAR0 = 0xc808, DEPCMD = 0xc80c
};
#define DCTL_RUN (1u << 31)
#define DCTL_RESET (1u << 30)
#define DSTS_HALTED (1u << 22)
enum {CmdSetConfig = 1, CmdSetResource = 2, CmdStall = 4, CmdClearStall = 5, CmdStart = 6, CmdEnd = 8, CmdNewConfig = 9};
#define CMD_ACT (1u << 10)
#define CMD_FORCE (1u << 11)
enum {TrbNormal = 1, TrbSetup = 2, TrbStatus2 = 3, TrbStatus3 = 4, TrbData = 5};
#define TRB_HWO 1u
#define TRB_LST 2u
#define TRB_ISP 0x400u
#define TRB_IOC 0x800u
enum {EpBulkOut = 2, EpBulkIn = 3, EpNotify = 5};

static uint32_t rd(struct usb_gadget *g, uint32_t o) {return g->io->rd(g->io->ctx, UsbCtl, o);}
static void wr(struct usb_gadget *g, uint32_t o, uint32_t v) {if (usb_hw_may_write(UsbCtl, o)) g->io->wr(g->io->ctx, UsbCtl, o, v);}
static void rmw(struct usb_gadget *g, uint32_t o, uint32_t mask, uint32_t v) {wr(g, o, (rd(g, o) & ~mask) | v);}

/* ---- log ring ---- */
int usb_ring_put(struct usb_ring *r, const char *text, uint32_t n)
{
    const uint32_t head = r->head, tail = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    if (!r->data || n > r->size - (head - tail)) {++r->drops; return 0;}
    for (uint32_t i = 0; i < n; ++i) r->data[(head + i) & (r->size - 1)] = (uint8_t)text[i];
    __atomic_store_n(&r->head, head + n, __ATOMIC_RELEASE);
    return 1;
}
uint32_t usb_ring_get(struct usb_ring *r, uint8_t *out, uint32_t max)
{
    const uint32_t tail = r->tail, head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
    uint32_t n = head - tail;
    if (n > max) n = max;
    for (uint32_t i = 0; i < n; ++i) out[i] = r->data[(tail + i) & (r->size - 1)];
    __atomic_store_n(&r->tail, tail + n, __ATOMIC_RELEASE);
    return n;
}

/* ---- endpoint commands ---- */
static int command(struct usb_gadget *g, unsigned ep, uint32_t cmd, uint32_t p0, uint32_t p1, uint32_t p2)
{
    const uint32_t at = 16 * ep;
    wr(g, DEPCMDPAR0 + at, p0); wr(g, DEPCMDPAR1 + at, p1); wr(g, DEPCMDPAR2 + at, p2);
    wr(g, DEPCMD + at, cmd | CMD_ACT);
    for (unsigned n = 0; n < 5000; ++n) {
        const uint32_t v = rd(g, DEPCMD + at);
        if (!(v & CMD_ACT)) {
            if (!((v >> 12) & 15)) return (int)((v >> 16) & 0x7f);
            ++g->cmd_errors; g->last_bad_cmd = ep << 24 | (v & 0xffff);
            return -1;
        }
        g->io->delay_us(g->io->ctx, 1);
    }
    ++g->cmd_timeouts; g->last_bad_cmd = ep << 24 | cmd;
    return -2;
}
static int ep_config(struct usb_gadget *g, unsigned ep, unsigned type, unsigned mps, unsigned interval, int modify)
{
    const uint32_t p0 = type << 1 | mps << 3 | (ep & 1 ? (ep >> 1) << 17 : 0) | (modify ? 2u << 30 : 0);
    const uint32_t p1 = 1u << 8 | (ep < 2 ? 1u << 10 : 0) | interval << 16 | (uint32_t)ep << 25;
    if (command(g, ep, CmdSetConfig, p0, p1, 0) < 0) return -1;
    if (!modify && command(g, ep, CmdSetResource, 1, 0, 0) < 0) return -1;
    return 0;
}
static int start(struct usb_gadget *g, unsigned ep, uint32_t buffer, uint32_t bytes, unsigned type)
{
    volatile struct usb_trb *t = (volatile struct usb_trb *)(void *)(uintptr_t)(g->va + UgTrbs + 0x40 * ep);
    const uint64_t data = g->pa + buffer, trb = g->pa + UgTrbs + 0x40 * ep;
    t->bpl = (uint32_t)data; t->bph = (uint32_t)(data >> 32); t->size = bytes;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    t->ctrl = TRB_HWO | TRB_LST | TRB_ISP | TRB_IOC | type << 4;
    const int resource = command(g, ep, CmdStart, (uint32_t)(trb >> 32), (uint32_t)trb, 0);   /* the register write's barrier orders the TRB */
    if (resource < 0) return -1;
    g->active[ep] = 1; g->resource[ep] = (uint8_t)resource;
    return 0;
}
static void end(struct usb_gadget *g, unsigned ep)
{
    if (!g->active[ep]) return;
    (void)command(g, ep, CmdEnd | CMD_FORCE | (uint32_t)g->resource[ep] << 16, 0, 0, 0);
    g->active[ep] = 0;
}
static uint32_t remaining(struct usb_gadget *g, unsigned ep)
{
    return ((volatile struct usb_trb *)(void *)(uintptr_t)(g->va + UgTrbs + 0x40 * ep))->size & 0xffffff;
}

/* ---- descriptors ---- */
/* 0x1209:0x0001 is pid.codes' shared test ID for private experiments; it must not ship in a product. */
static const uint8_t device_descriptor[18] = {18, 1, 0x00, 0x02, 2, 0, 0, 64, 0x09, 0x12, 0x01, 0x00, 0x00, 0x01, 1, 2, 0, 1};
static const uint8_t qualifier[10] = {10, 6, 0x00, 0x02, 2, 0, 0, 64, 1, 0};
enum {ConfigBytes = 67};
static uint32_t config_descriptor(uint8_t *d, int high, uint8_t type)
{
    static const uint8_t c[ConfigBytes] = {
        9, 2, ConfigBytes, 0, 2, 1, 0, 0xc0, 250,           /* self powered, 500 mA: what a standard port gives */
        9, 4, 0, 0, 1, 2, 2, 1, 0,
        5, 0x24, 0, 0x10, 1, 5, 0x24, 1, 0, 1, 4, 0x24, 2, 2, 5, 0x24, 6, 0, 1,
        7, 5, 0x82, 3, 16, 0, 9,
        9, 4, 1, 0, 2, 10, 0, 0, 0,
        7, 5, 0x01, 2, 64, 0, 0,
        7, 5, 0x81, 2, 64, 0, 0};
    memcpy(d, c, ConfigBytes);
    d[1] = type;
    if (high) {d[57] = d[64] = 0; d[58] = d[65] = 2;}       /* 512 */
    else d[43] = 32;                                     /* full speed: 32 ms, high speed: 2^(9-1) microframes, also 32 ms */
    return ConfigBytes;
}
static uint32_t string_descriptor(uint8_t *d, unsigned index)
{
    static const char *const text[3] = {0, "UniXNU", "amethyst kernel log"};
    if (!index) {d[0] = 4; d[1] = 3; d[2] = 9; d[3] = 4; return 4;}
    if (index > 2) return 0;
    uint32_t n = 2;
    for (const char *s = text[index]; *s; ++s) {d[n++] = (uint8_t)*s; d[n++] = 0;}
    d[0] = (uint8_t)n; d[1] = 3;
    return n;
}

/* ---- control endpoint ---- */
static void arm_setup(struct usb_gadget *g)
{
    g->phase = UgSetupPhase; g->status_seen = 0;
    (void)start(g, 0, UgSetup, 8, TrbSetup);
}
static void stall_control(struct usb_gadget *g)
{
    end(g, 0); end(g, 1);
    (void)command(g, 0, CmdStall, 0, 0, 0);
    ++g->stalls;
    arm_setup(g);
}
static void start_status(struct usb_gadget *g)
{
    g->phase = UgStatus;
    (void)start(g, g->status_ep, UgSetup, 0, g->three_stage ? TrbStatus3 : TrbStatus2);
}
static void want_status(struct usb_gadget *g, unsigned ep, int three_stage)
{
    g->phase = UgWaitStatus; g->status_ep = (uint8_t)ep; g->three_stage = (uint8_t)three_stage;
    if (g->status_seen & (1u << ep)) start_status(g);
}
static void unconfigure(struct usb_gadget *g)
{
    for (unsigned ep = 2; ep < UgEps; ++ep) {
        if (g->halted[ep]) (void)command(g, ep, CmdClearStall, 0, 0, 0);
        end(g, ep); g->halted[ep] = 0;
    }
    if (g->configured) wr(g, DALEPENA, 3);
    g->configured = 0; g->dtr = 0;
}
static void start_out(struct usb_gadget *g) {(void)start(g, EpBulkOut, UgOut, UgOutBytes, TrbNormal);}
static int configure(struct usb_gadget *g)
{
    const unsigned mps = g->speed == 0 ? 512 : 64;
    unconfigure(g);
    if (command(g, 0, CmdNewConfig | 2u << 16, 0, 0, 0) < 0) return -1;
    /* interval field: bInterval - 1 */
    if (ep_config(g, EpBulkOut, 2, mps, 0, 0) || ep_config(g, EpBulkIn, 2, mps, 0, 0) ||
        ep_config(g, EpNotify, 3, 16, g->speed == 0 ? 8 : 5, 0)) return -1;
    wr(g, DALEPENA, 3 | 1u << EpBulkOut | 1u << EpBulkIn | 1u << EpNotify);
    g->configured = 1;
    start_out(g);
    return 0;
}
static int endpoint_of(const struct usb_gadget *g, unsigned index)
{
    const int ep = index == 0x01 ? EpBulkOut : index == 0x81 ? EpBulkIn : index == 0x82 ? EpNotify : -1;
    return g->configured ? ep : -1;
}
static void handle_setup(struct usb_gadget *g)
{
    uint8_t d[256];
    uint32_t n = 0;
    int ok = 0;
    for (unsigned i = 0; i < 8; ++i) g->setup[i] = g->va[UgSetup + i];
    const uint8_t type = g->setup[0], request = g->setup[1];
    const unsigned value = g->setup[2] | g->setup[3] << 8, index = g->setup[4] | g->setup[5] << 8, length = g->setup[6] | g->setup[7] << 8;
    ++g->setups;
    g->status_seen = 0;
    memset(d, 0, sizeof d);
    if ((type & 0x80) && length) {
        if (type == 0x80 && request == 6) {                                     /* GET_DESCRIPTOR */
            const unsigned kind = value >> 8, which = value & 255;
            if (kind == 1) {memcpy(d, device_descriptor, n = sizeof device_descriptor);}
            else if (kind == 2 && !which) n = config_descriptor(d, g->speed == 0, 2);
            else if (kind == 3) n = string_descriptor(d, which);
            else if (kind == 6) {memcpy(d, qualifier, n = sizeof qualifier);}
            else if (kind == 7 && !which) n = config_descriptor(d, g->speed != 0, 7);
        } else if (request == 0 && (type & 0x7f) <= 2) {                        /* GET_STATUS */
            const int ep = (type & 0x7f) == 2 && (index & 0x7f) ? endpoint_of(g, index) : 0;
            if (ep >= 0) {n = 2; d[0] = (uint8_t)(type == 0x80 ? 1 : type == 0x82 ? g->halted[ep] : 0);}
        } else if (type == 0x80 && request == 8) {n = 1; d[0] = (uint8_t)g->configured;}
        else if (type == 0x81 && request == 10 && index < 2 && g->configured) n = 1;
        else if (type == 0xa1 && request == 0x21) {memcpy(d, g->line, n = 7);}  /* GET_LINE_CODING */
        if (n > length) n = length;
        /* no answer here is a multiple of 64 and shorter than asked for, so none needs a closing empty packet */
        if (!n || (n < length && !(n & 63))) {stall_control(g); return;}
        for (uint32_t i = 0; i < n; ++i) g->va[UgEp0Data + i] = d[i];
        g->phase = UgDataIn;
        (void)start(g, 1, UgEp0Data, n, TrbData);
        return;
    }
    if (length) {                                                                /* data from the computer: SET_LINE_CODING only */
        if (type != 0x21 || request != 0x20 || length != 7) {stall_control(g); return;}
        g->phase = UgDataOut;
        (void)start(g, 0, UgEp0Data, 64, TrbData);
        return;
    }
    if (type == 0 && request == 5 && value < 128) {                             /* SET_ADDRESS: the core applies it after the status stage */
        g->address = value; rmw(g, DCFG, 0x7f << 3, value << 3); ok = 1;
    } else if (type == 0 && request == 9 && value <= 1) {
        if (value) ok = !configure(g); else {unconfigure(g); ok = 1;}
    } else if (type == 1 && request == 11 && !value && index < 2 && g->configured) ok = 1;
    else if (type == 2 && (request == 1 || request == 3) && !value) {           /* ENDPOINT_HALT */
        const int ep = endpoint_of(g, index);
        if (ep >= 0) {
            ok = 1;
            end(g, (unsigned)ep);
            (void)command(g, (unsigned)ep, request == 3 ? CmdStall : CmdClearStall, 0, 0, 0);
            g->halted[ep] = request == 3;
            if (request == 1 && ep == EpBulkOut) start_out(g);
        }
    } else if (type == 0x21 && request == 0x22) {g->dtr = value & 1; ok = 1;}   /* SET_CONTROL_LINE_STATE: a program opened the port */
    else if (type == 0x21 && request == 0x23) ok = 1;                           /* SEND_BREAK */
    if (!ok) {stall_control(g); return;}
    want_status(g, 1, 0);
}
static void control_complete(struct usb_gadget *g, unsigned ep)
{
    switch (g->phase) {
    case UgSetupPhase: if (ep == 0) handle_setup(g); break;
    case UgDataIn: if (ep == 1) want_status(g, 0, 1); break;
    case UgDataOut:
        if (ep) break;
        if (64 - (remaining(g, 0) > 64 ? 64 : remaining(g, 0)) == 7) for (unsigned i = 0; i < 7; ++i) g->line[i] = g->va[UgEp0Data + i];
        want_status(g, 1, 1);
        break;
    case UgStatus: if (ep == g->status_ep) arm_setup(g); break;
    case UgWaitStatus: break;
    }
}
static void control_not_ready(struct usb_gadget *g, unsigned ep, unsigned status)
{
    if ((status & 3) == 2) {
        g->status_seen |= (uint8_t)(1u << ep);
        if (g->phase == UgWaitStatus && ep == g->status_ep) start_status(g);
    } else if ((status & 3) == 1 && ((g->phase == UgDataIn && ep == 0) || (g->phase == UgDataOut && ep == 1))) {
        stall_control(g);   /* the data moves the other way */
    }
}

/* ---- data ---- */
static void pump(struct usb_gadget *g)
{
    if (!g->configured || !g->dtr || g->active[EpBulkIn] || g->halted[EpBulkIn] || !g->source) return;
    /* never a multiple of the packet size: the short packet hands the data to the computer's program at once */
    const uint32_t n = g->source(g->source_ctx, (uint8_t *)(uintptr_t)(g->va + UgIn), UgInBytes - 1);
    if (!n) return;
    uint32_t send = n;
    if (!(send & 63)) {g->va[UgIn + n] = '\n'; ++send;}
    g->in_len = send;
    if (start(g, EpBulkIn, UgIn, send, TrbNormal)) g->dropped += send;
}

/* ---- device events ---- */
static void bus_reset(struct usb_gadget *g)
{
    ++g->resets;
    unconfigure(g);
    g->address = 0; rmw(g, DCFG, 0x7f << 3, 0);
    if (g->phase != UgSetupPhase) stall_control(g);
}
static void device_event(struct usb_gadget *g, unsigned type)
{
    switch (type) {
    case 0: ++g->disconnects; unconfigure(g); break;
    case 1: bus_reset(g); break;
    case 2:
        ++g->connects;
        g->speed = rd(g, DSTS) & 7;
        (void)ep_config(g, 0, 0, 64, 0, 1); (void)ep_config(g, 1, 0, 64, 0, 1);
        break;
    default: break;
    }
}
static void endpoint_event(struct usb_gadget *g, uint32_t e)
{
    const unsigned ep = (e >> 1) & 31, type = (e >> 6) & 15, status = (e >> 12) & 15;
    if (ep >= UgEps) {++g->bad_events; return;}
    if (type == 1) {
        if (!g->active[ep]) return;      /* ended meanwhile */
        g->active[ep] = 0;
        if (ep < 2) control_complete(g, ep);
        else if (ep == EpBulkIn) {const uint32_t left = remaining(g, ep); if (left <= g->in_len) g->sent += g->in_len - left;}
        else if (ep == EpBulkOut && g->configured) start_out(g);
    } else if (type == 3 && ep < 2) control_not_ready(g, ep, status);
}
uint32_t ug_poll(struct usb_gadget *g)
{
    if (!g->running) return 0;
    const uint32_t bytes = rd(g, GEVNTCOUNT) & 0xfffc;
    if (bytes > UgEventBytes) {++g->bad_events; return 0;}   /* the registers read as ones: nothing here can be trusted */
    for (uint32_t done = 0; done < bytes; done += 4) {
        const uint32_t e = *(volatile uint32_t *)(void *)(uintptr_t)(g->va + UgEvents + g->event_at);
        g->event_at = (g->event_at + 4) % UgEventBytes;
        ++g->events;
        if (!(e & 1)) endpoint_event(g, e);
        else if (!((e >> 1) & 0x7f)) device_event(g, (e >> 8) & 15);
        else ++g->bad_events;
        wr(g, GEVNTCOUNT, 4);
    }
    pump(g);
    return bytes / 4;
}
int ug_start(struct usb_gadget *g, const struct usb_io *io, volatile uint8_t *va, uint64_t pa, ug_source source, void *source_ctx)
{
    memset(g, 0, sizeof *g);
    g->io = io; g->va = va; g->pa = pa; g->source = source; g->source_ctx = source_ctx;
    static const uint8_t line[7] = {0x00, 0xc2, 0x01, 0x00, 0, 0, 8};   /* 115200 8N1; no meaning here */
    memcpy(g->line, line, 7);
    if (pa & (UgEventBytes - 1)) return -1;
    for (uint32_t i = 0; i < UgIn; i += 4) *(volatile uint32_t *)(void *)(uintptr_t)(va + i) = 0;
    wr(g, DCTL, (rd(g, DCTL) & ~DCTL_RUN) | DCTL_RESET);
    unsigned n = 0;
    while (rd(g, DCTL) & DCTL_RESET) {if (++n > 200) return -2; io->delay_us(io->ctx, 1000);}
    io->delay_us(io->ctx, 50000);   /* the 3.1 core needs 50 ms before its registers are used */
    rmw(g, GCTL, 3u << 12 | 3u << 4, 2u << 12 | 1u);                /* device; no scale-down; VU snps,disable-clk-gating */
    rmw(g, GUCTL1, 0, 1u << 26);                                    /* no 125 MHz pipe clock at high speed */
    rmw(g, GUSB2PHYCFG, 1u << 6 | 1u << 8, 0);                      /* no PHY suspend or sleep: commands would hang */
    rmw(g, GUSB3PIPECTL, 1u << 17, 0);
    wr(g, GEVNTADRLO, (uint32_t)(pa + UgEvents)); wr(g, GEVNTADRHI, (uint32_t)((pa + UgEvents) >> 32));
    wr(g, GEVNTSIZ, 1u << 31 | UgEventBytes);                       /* bit 31: no interrupt is raised */
    wr(g, GEVNTCOUNT, rd(g, GEVNTCOUNT) & 0xfffc);
    rmw(g, DCFG, 7u | 0x7f << 3 | 1u << 22, 0);                     /* high speed, address 0, no link power management */
    if (command(g, 0, CmdNewConfig, 0, 0, 0) < 0 || ep_config(g, 0, 0, 64, 0, 0) || ep_config(g, 1, 0, 64, 0, 0)) return -3;
    wr(g, DALEPENA, 3);
    wr(g, DEVTEN, 1u << 0 | 1u << 1 | 1u << 2 | 1u << 9 | 1u << 11);
    arm_setup(g);
    if (!g->active[0]) return -4;
    rmw(g, DCTL, 0xfu << 5, DCTL_RUN);
    for (n = 0; rd(g, DSTS) & DSTS_HALTED; ++n) {if (n > 1000) return -5; io->delay_us(io->ctx, 10);}
    g->running = 1;
    return 0;
}
int ug_stop(struct usb_gadget *g)
{
    if (!g->io) return 0;
    unconfigure(g);
    end(g, 0); end(g, 1);
    g->running = 0;
    rmw(g, DCTL, DCTL_RUN, 0);
    for (unsigned n = 0; n < 2000; ++n) {
        if (rd(g, DSTS) & DSTS_HALTED) return 0;
        const uint32_t pending = rd(g, GEVNTCOUNT) & 0xfffc;
        if (pending && pending <= UgEventBytes) wr(g, GEVNTCOUNT, pending);
        g->io->delay_us(g->io->ctx, 50);
    }
    return -1;
}
