/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Declarations written for this board: only what BlueTool.c and Type0.c call, so both build without an Apple SDK. */
#pragma once
#include <stddef.h>
int sysctlbyname(const char *, void *, size_t *, void *, size_t);
