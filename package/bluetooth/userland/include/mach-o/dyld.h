/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Declarations written for this board: only what BlueTool.c and Type0.c call, so both build without an Apple SDK. */
#pragma once
#include <mach-o/loader.h>
const struct mach_header_64 *_dyld_get_image_header(uint32_t);
intptr_t _dyld_get_image_vmaddr_slide(uint32_t);
