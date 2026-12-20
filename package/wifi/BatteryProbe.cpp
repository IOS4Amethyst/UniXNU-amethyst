// SPDX-License-Identifier: BSD-2-Clause-Patent
// amethyst: filipnavara/UniXNU-asteroids 1913e0d package/BatteryProbe.cpp; the DSP runs on AmethystWpssRemote.cpp's thread with adsp=2.
// Starts the battery power source (ShengBattery.cpp) whenever the audio DSP runs (sheng-adsp=2: the values come from the DSP's battery
// manager); sheng-battery=0 leaves it off, sheng-battery=1 asks for it without the DSP argument. It registers that file's classes with the
// kernel's module (its static initializer, which the build takes out of __mod_init_func), then creates the service, which is published
// once the first refresh is complete.
#include <IOKit/IOService.h>
#include "BoardClasses.h"
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_battery_static_init(void) __asm__("__GLOBAL__sub_I_ShengBattery.cpp");
extern "C" void sheng_battery_start(void);
// See ShengBattery.cpp for the meaning of each entry.
extern "C" {volatile int32_t native_battery_stats[16];}

extern "C" void sheng_battery_probe(void) {
    unsigned enabled = 0, adsp = 0;   // amethyst: adsp defaults to 0 (AmethystWpssRemote.cpp), so the battery service is off unless adsp=2
    PE_parse_boot_argn("adsp", &adsp, sizeof adsp);
    if (!PE_parse_boot_argn("battery", &enabled, sizeof enabled)) enabled = adsp == 2;
    if (enabled != 1 || native_battery_stats[0]) return;
    if (const OSReturn status = OSKextRegisterBoardClasses(g_kernel_kmod_info.name, native_battery_static_init)) {
        native_battery_stats[0] = status == kOSKextReturnNoMemory ? -10 : -11;
        return;
    }
    sheng_battery_start();
}
