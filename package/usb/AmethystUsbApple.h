/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* usb=5: Apple's own USB device stack (AppleUSBXDCI, IOUSBDeviceFamily) on this phone's controller. AmethystUsb.cpp decides when the port
 * may be used and runs the hardware steps of UsbHw.c; everything here is called from its one thread. */
#pragma once
#include <stddef.h>
#include "UsbHw.h"
const char *amethyst_usb_apple_map(void);                         // the stream's coherent identity mapping; the error or nullptr, once
int amethyst_usb_apple_start(const struct usb_io *io);            // loads Apple's driver and starts the controller, once; 0 or an error
int amethyst_usb_apple_cable(bool connected);                     // 0; -1: the stack did not let go of the controller
void amethyst_usb_apple_poll(void);                               // now and then: asks for power until Apple's driver can take the request
void amethyst_usb_apple_text(char *out, size_t cap, bool live);   // live: the controller may be read
