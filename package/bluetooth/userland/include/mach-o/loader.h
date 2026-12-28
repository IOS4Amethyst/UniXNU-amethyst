/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Declarations written for this board: only what BlueTool.c and Type0.c call, so both build without an Apple SDK. */
#pragma once
#include <stdint.h>
struct mach_header_64 {uint32_t magic; int32_t cputype, cpusubtype; uint32_t filetype, ncmds, sizeofcmds, flags, reserved;};
struct load_command {uint32_t cmd, cmdsize;};
struct uuid_command {uint32_t cmd, cmdsize; uint8_t uuid[16];};
#define LC_UUID 0x1b
