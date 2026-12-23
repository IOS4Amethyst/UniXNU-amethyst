// SPDX-License-Identifier: BSD-2-Clause-Patent
// "The haptics firmware is ready", as iOS looks for it. audiomxd starts its haptic engine (AudioToolbox HapticServerManager, 24A446
// iPhone17,2 dyld cache: AudioToolboxServerInit) only when all three hold:
//   1. MobileGestalt answers DeviceSupportsClosedLoopHaptics, from closed-loop in the device tree's /product/haptics;
//   2. the VirtualAudioDevice_Actuator is there and routed to the actuator, which is NativeIOA2Audio's Actuator endpoint here;
//   3. IOServiceMatching("AHSFirmwareReadyNotifier") finds a service. That is a match by class, so a property of that name does not do.
// On Apple's phones the haptics coprocessor's kext publishes the class once its firmware runs, with a FirmwareReadyTimestamp property.
// Here the motor's driver (AmethystHapticsProbe.cpp) publishes it once the part is up.
// The build takes this file's static initializer out of __mod_init_func; the probe registers it under the kext lock (BoardClasses.h).
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>

class AHSFirmwareReadyNotifier : public IOService {
    OSDeclareDefaultStructors(AHSFirmwareReadyNotifier)
};
OSDefineMetaClassAndStructors(AHSFirmwareReadyNotifier, IOService)

extern "C" bool amethyst_haptics_ready_publish(void) {
    AHSFirmwareReadyNotifier *ready = OSTypeAlloc(AHSFirmwareReadyNotifier);
    if (!ready || !ready->init() || !ready->attach(IOService::getPlatform())) {
        if (ready) ready->release();
        return false;
    }
    ready->setProperty("FirmwareReadyTimestamp", mach_absolute_time(), 64);
    ready->registerService();
    ready->release();   // the platform's attachment keeps it
    return true;
}
