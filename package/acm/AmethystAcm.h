// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "AcmStore.h"
class IOService;
extern "C" {
IOService *amethyst_acm_allocate(void);                                                             // AmethystAcm.cpp
int32_t amethyst_acm_command(const void *in, size_t inSize, void *out, size_t *outSize);            // AcmStart.cpp, under the store's lock
}
