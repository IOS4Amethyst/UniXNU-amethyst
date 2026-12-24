/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Switches in the device tree's /chosen (u32, set with scripts/adt-chosen-u32.py), for the ones the 1,023-byte command line has no room for:
 * amethyst-thermal (as thermal=N, which wins) and amethyst-gpu-rest (milliseconds; patches/gpu-board/a810-rest-level.patch). */
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <string.h>
extern "C" bool amethyst_chosen_u32(const char *name, uint32_t *value);
extern "C" bool amethyst_chosen_u32(const char *name, uint32_t *value) {
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) return false;
    OSData *data = OSDynamicCast(OSData, chosen->getProperty(name));
    const bool found = data && data->getLength() == 4;
    if (found) memcpy(value, data->getBytesNoCopy(), 4);
    chosen->release();
    return found;
}
