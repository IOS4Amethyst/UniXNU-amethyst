// SPDX-License-Identifier: BSD-2-Clause-Patent
// Test generator 0 -> CSID 0 -> TFE 0, output RDI 0: one untouched 8-bit picture in memory. No kernel calls: tests/camera_raw_host.c.
#ifndef AMETHYST_CAMERA_RAW_H
#define AMETHYST_CAMERA_RAW_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define CAMERA_BASE 0x0ac00000ull
#define CAMERA_SIZE 0x00100000ull
enum {CameraCpas = 0x13000, CameraTfe0 = 0x62000, CameraTpg0 = 0xf6000};      // CSID 0 and TFE 0 share one window
struct CameraIo {
    void *context;
    uint32_t (*read)(void *, uint32_t offset);
    void (*write)(void *, uint32_t offset, uint32_t value);
    void (*delay_us)(void *, unsigned us);
};
struct CameraVersions {uint32_t cpas, csid, tfe, bus, tpg;};
enum CameraRawStep {CameraRawOk, CameraRawSize, CameraRawCsidReset, CameraRawTfeReset, CameraRawNoFrame, CameraRawErrors};
struct CameraRawResult {uint32_t step, bus[2], top[3], rx, path, measured, address, violation, overflow;};
void camera_versions(const struct CameraIo *, struct CameraVersions *);
// One picture of width x height bytes at address (what the camera's SMMU streams see, 16-byte rows). True: written completely, without an error.
// The generator and the writer are stopped on every way out.
bool camera_raw_capture(const struct CameraIo *, uint32_t address, uint32_t width, uint32_t height, struct CameraRawResult *);
#ifdef __cplusplus
}
#endif
#endif
