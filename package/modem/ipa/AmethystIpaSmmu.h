/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Context bank, ASID and stream-match choice for the IPA's AP stream (0x4a0) in the firmware-managed apps SMMU, from the state read at
 * run time. Forked from the sdx70 port's QcomIpaSmmu.h. */
#ifndef AMETHYST_IPA_SMMU_H
#define AMETHYST_IPA_SMMU_H
#include "AmethystIpaV52.h"
#include "upstream/ArmSmmu4K.h"
#ifdef __cplusplus
extern "C" {
#endif
/* The top bank is the bypass bank that UFS, touch, audio and Wi-Fi share (package/wifi/SmmuBypass.h), and the UFS driver may fall
 * back to any of the next seven (drivers/NativeUfs/SmmuTakeover.h). Never picked, even when they look idle. */
#define AIPA_SMMU_RESERVED_TOP 8u

struct aipa_smmu_io {
    void *context;
    uint32_t (*read)(void *context, uint32_t offset);
    void (*write)(void *context, uint32_t offset, uint32_t value); /* completes a barrier before returning */
};
struct aipa_smmu_domain {
    unsigned bank, asid, slot, pages, banks;
    uint32_t id0, id1, id2;
    unsigned routed;
};
enum { AipaSmmuUnsupported = -1, AipaSmmuMapped = -2, AipaSmmuNoSlot = -3, AipaSmmuNoBank = -4, AipaSmmuNoAsid = -5, AipaSmmuReadback = -6 };
/* Reads only. The caller holds whatever keeps other drivers from claiming a stream-match slot. */
int aipa_smmu_pick(const struct aipa_smmu_io *io, struct aipa_smmu_domain *d);
/* S2CR before SMR, each read back; a mismatch takes the stream down again. */
int aipa_smmu_route(const struct aipa_smmu_io *io, struct aipa_smmu_domain *d);
void aipa_smmu_unroute(const struct aipa_smmu_io *io, struct aipa_smmu_domain *d);
unsigned aipa_smmu_output_bits(uint32_t id2);
/* The three things the IPA may reach: its IMEM, the arena and SMEM item 497. Nothing else is mapped. */
int aipa_smmu_ranges(ArmSmmu4KRange out[3], unsigned output_bits, uint64_t arena_pa, uint32_t arena_bytes, uint32_t smem_pa);
#ifdef __cplusplus
}
#endif
#endif
