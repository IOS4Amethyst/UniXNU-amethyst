// SPDX-License-Identifier: BSD-2-Clause-Patent
// Between AmethystSensors.cpp (the hub's thread) and AmethystSensorHid.cpp (what iOS sees).
#pragma once
#include <stddef.h>
#include <stdint.h>
class IOService;
extern "C" {
// AmethystSensorHid.cpp; none of them runs before its classes are registered.
void amethyst_sensor_hid_static_init(void) __asm__("__GLOBAL__sub_I_AmethystSensorHid.cpp");
IOService *amethyst_sensor_hid_allocate(unsigned kind);                 // SHR_*
void amethyst_sensor_hid_orientation(int state);
void amethyst_sensor_hid_motion(unsigned kind, const int32_t q16[3]);
void amethyst_sensor_hid_fused(unsigned kind, const uint8_t *report);     // SHR_FUSED6 or SHR_FUSED9; the 88 bytes of SensorsCompass.c
void amethyst_sensor_hid_row(char *line, size_t size);
// AmethystSensors.cpp
void amethyst_sensor_demand(unsigned kind, uint32_t interval_us);
void amethyst_sensor_log(const char *line);
}
