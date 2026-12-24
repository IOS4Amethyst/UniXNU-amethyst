/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* When the port may act as a USB device. Charging comes first: D+ and D- belong to charger detection until the battery manager has
 * reported a computer's port, unchanged, for the settle time; a dedicated charger never sees the PHY. Host mode is only recognised, never
 * entered: the phone would have to feed the port, and nothing here can do that. */
#ifndef AMETHYST_USB_ROLE_H
#define AMETHYST_USB_ROLE_H
#include <stdint.h>
enum usb_role {RoleNone, RoleDevice};
enum {RoleSettleMs = 3000};
struct usb_role_state {enum usb_role role, candidate; uint32_t held_ms, changes;};
/* online: 1, 0, -1 unknown. type, adapter: POWER_SUPPLY_USB_TYPE as the battery manager gives it (1 SDP, 2 DCP, 3 CDP), -1 unknown. */
static inline enum usb_role usb_role_wanted(int online, int type, int adapter, int any_type)
{
    if (online != 1) return RoleNone;
    if (any_type) return RoleDevice;
    const int t = type == 1 || type == 3, a = adapter == 1 || adapter == 3;
    if (type == 2 || adapter == 2) return RoleNone;
    if (adapter >= 1) return a ? RoleDevice : RoleNone;
    return t ? RoleDevice : RoleNone;
}
/* Leaving is immediate, entering waits. Returns 1 when the role changed. */
static inline int usb_role_step(struct usb_role_state *s, enum usb_role wanted, uint32_t elapsed_ms)
{
    if (wanted == s->role) {s->candidate = wanted; s->held_ms = 0; return 0;}
    if (wanted == RoleNone) {s->role = s->candidate = RoleNone; s->held_ms = 0; ++s->changes; return 1;}
    if (s->candidate != wanted) {s->candidate = wanted; s->held_ms = 0; return 0;}
    s->held_ms += elapsed_ms;
    if (s->held_ms < RoleSettleMs) return 0;
    s->role = wanted; s->held_ms = 0; ++s->changes;
    return 1;
}
#endif
