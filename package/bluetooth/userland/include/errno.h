/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Declarations written for this board: only what BlueTool.c and Type0.c call, so both build without an Apple SDK. */
#pragma once
/* Darwin's numbers, not the build host's. */
int *__error(void);
#define errno (*__error())
#define EPERM 1
#define EIO 5
#define EINVAL 22
#define ENOTSUP 45
#define ENETDOWN 50
