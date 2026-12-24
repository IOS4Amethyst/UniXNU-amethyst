/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A small USB 2 device on the Synopsys DWC3 core: one CDC-ACM serial function that sends the kernel's log to a computer. Polled, no
 * interrupts, no Apple classes. What the computer sends is thrown away: there is no command channel. Written for this port from the
 * register and TRB layouts that mainline Linux documents (drivers/usb/dwc3/core.h, gadget.c, ep0.c; no code taken). */
#ifndef AMETHYST_USB_GADGET_H
#define AMETHYST_USB_GADGET_H
#include <stdint.h>
#include "UsbHw.h"
#ifdef __cplusplus
extern "C" {
#endif

/* One physically contiguous block, aligned to 4 KiB, non-cacheable */
enum {
    UgEvents = 0x0000, UgEventBytes = 0x1000, UgTrbs = 0x1000, UgEp0Data = 0x1400, UgEp0Bytes = 0x200, UgSetup = 0x1800,
    UgOut = 0x2000, UgOutBytes = 0x200, UgIn = 0x4000, UgInBytes = 0x4000, UgBytes = 0x8000
};
struct usb_trb {uint32_t bpl, bph, size, ctrl;};
enum ug_phase {UgSetupPhase, UgDataIn, UgDataOut, UgWaitStatus, UgStatus};
enum {UgEps = 6};   /* physical endpoints 0/1 control, 2 bulk out, 3 bulk in, 5 interrupt in (4 unused) */

/* Fills out with at most max bytes of log; returns the count. */
typedef uint32_t (*ug_source)(void *ctx, uint8_t *out, uint32_t max);

struct usb_gadget {
    const struct usb_io *io;
    volatile uint8_t *va;
    uint64_t pa;
    ug_source source;
    void *source_ctx;
    uint32_t event_at, running, speed, configured, dtr, address, in_len;
    enum ug_phase phase;
    uint8_t setup[8], line[7], status_ep, status_seen, three_stage;
    uint8_t active[UgEps], resource[UgEps], halted[UgEps];
    /* diagnostics */
    uint32_t resets, connects, setups, stalls, events, bad_events, cmd_errors, cmd_timeouts, last_bad_cmd, disconnects;
    uint64_t sent, dropped;
};
int ug_start(struct usb_gadget *g, const struct usb_io *io, volatile uint8_t *va, uint64_t pa, ug_source source, void *source_ctx);
uint32_t ug_poll(struct usb_gadget *g);    /* handles what is pending, at most one buffer of events; returns their number */
int ug_stop(struct usb_gadget *g);         /* 0 once the controller has halted: only then may the memory be reused */

/* Single-writer, single-reader byte ring for the log rows; a write that does not fit is dropped whole. */
struct usb_ring {uint8_t *data; uint32_t size; volatile uint32_t head, tail; uint32_t drops;};   /* size: a power of two */
int usb_ring_put(struct usb_ring *r, const char *text, uint32_t n);
uint32_t usb_ring_get(struct usb_ring *r, uint8_t *out, uint32_t max);
#ifdef __cplusplus
}
#endif
#endif
