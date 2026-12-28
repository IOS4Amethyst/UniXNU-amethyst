// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: contacts from while the screen was off stay hidden (package/touch/GoodixContacts.h goodix_contacts_screen).
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../package/touch/GoodixContacts.h"
static struct GoodixContacts c; static struct GoodixContactScreen h; static struct GoodixDiffState d; static struct GoodixContactReport r;
static void frame(int off, unsigned a, unsigned b) {       // serials down (0: none), a the first finger
    d.pressed = a != 0; d.serial = a; d.two.down = b != 0; d.two.serial = b; d.frameUs = 8000;
    goodix_contacts_report(&c, &d, &r); goodix_contacts_screen(&h, &c, off, &r);
}
int main(void) {
    goodix_contacts_reset(&c, 8);
    frame(0, 1, 0); assert(r.count == 1); const int id = r.id[0]; frame(0, 1, 0); assert(r.count == 1 && r.id[0] == id);
    frame(1, 1, 0); assert(!r.count);                       // screen off lifts it
    frame(0, 1, 0); assert(!r.count);                       // still held after the screen comes on: hidden
    frame(0, 1, 2); assert(r.count == 1 && r.id[0] == c.finger[1].id);   // a real finger beside it works
    frame(0, 2, 0); assert(r.count == 1 && r.id[0] == c.finger[0].id);   // the held one lifts, the finger moves to slot 0 and stays
    frame(0, 0, 0); assert(!r.count && !h.held);
    frame(0, 3, 0); assert(r.count == 1);                   // the next press is normal
    frame(0, 0, 0); frame(1, 4, 5); assert(!r.count && h.held == 2); frame(0, 4, 5); assert(!r.count);
    frame(0, 0, 0); frame(0, 6, 7); assert(r.count == 2 && h.hidden == 3);
    puts("contacts across screen off: PASS"); return 0;
}
