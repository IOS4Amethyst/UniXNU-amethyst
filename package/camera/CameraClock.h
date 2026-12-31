// SPDX-License-Identifier: BSD-2-Clause-Patent
// Power and clocks of the SM7635 camera block at one fixed speed (SVS). No kernel calls: tests/camera_clock_host.c runs it on the PC.
#ifndef AMETHYST_CAMERA_CLOCK_H
#define AMETHYST_CAMERA_CLOCK_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define CAMERA_GCC_BASE 0x00126000ull       // the camera's rows of the global clock controller
#define CAMERA_CC_BASE 0x0adb0000ull
#define CAMERA_CC_SIZE 0x00040000ull
#define CAMERA_LEVEL_CX 128u                // SVS: the rates below
#define CAMERA_LEVEL_MX 192u                // SVS_L1: PLL0 at 1200 MHz
enum CameraWindow {CameraGcc, CameraCc};
enum CameraClockStep {CameraClockOk, CameraClockBusy, CameraClockPower, CameraClockPll0, CameraClockPll4, CameraClockRoot, CameraClockBranch};
struct CameraClockIo {
    void *context;
    uint32_t (*read)(void *, enum CameraWindow, uint32_t offset);
    void (*write)(void *, enum CameraWindow, uint32_t offset, uint32_t value);
    void (*delay_us)(void *, unsigned us);
};
struct CameraClock {bool on; uint32_t step, offset, value;};     // which step failed, at which register, what it read
// Everything, or nothing: a failure turns off what was already on. The voltage votes are the caller's, before on and after off.
bool camera_clock_on(const struct CameraClockIo *, struct CameraClock *);
void camera_clock_off(const struct CameraClockIo *, struct CameraClock *);
#ifdef __cplusplus
}
#endif
#endif
