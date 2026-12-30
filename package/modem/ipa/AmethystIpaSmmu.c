/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "AmethystIpaSmmu.h"

#define VALID 0x80000000u
#define SMR(i) (0x800u + 4u * (i))
#define S2CR(i) (0xc00u + 4u * (i))
#define FSR_FAULTS 0xc00001feu

static uint32_t rd(const struct aipa_smmu_io *io, uint32_t at) { return io->read(io->context, at); }
static void wr(const struct aipa_smmu_io *io, uint32_t at, uint32_t v) { io->write(io->context, at, v); }

unsigned aipa_smmu_output_bits(uint32_t id2)
{
    static const uint8_t bits[8] = { 32, 36, 40, 42, 44, 48, 0, 0 };
    return bits[id2 >> 4 & 7u];
}

int aipa_smmu_pick(const struct aipa_smmu_io *io, struct aipa_smmu_domain *d)
{
    const struct aipa_smmu_domain empty = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    *d = empty;
    d->id0 = rd(io, 0x20);
    d->id1 = rd(io, 0x24);
    d->id2 = rd(io, 0x28);
    unsigned slots = d->id0 & 255u;
    d->banks = d->id1 & 255u;
    d->pages = 1u << ((d->id1 >> 28 & 7u) + 1u);
    const uint32_t scr0 = rd(io, 0);
    /* Stage 1, stream matching without extended ids, AArch64 4K tables, 4K register pages; enabled, unmatched streams faulting. */
    if (!(d->id0 & 1u << 30) || !(d->id0 & 1u << 27) || (d->id0 & 1u << 8) || !(d->id2 & 1u << 12) || d->id1 >> 31 || !slots ||
        d->banks < 2u + AIPA_SMMU_RESERVED_TOP || d->banks > 128u || (d->pages + d->banks) * 4096u > AIPA_SMMU_SIZE ||
        (scr0 & 1u) || !(scr0 & 1u << 10))
        return AipaSmmuUnsupported;
    if (slots > 128u) slots = 128u; /* the firmware exposes no more, as SmmuBypass.h */

    uint8_t used[128] = { 0 };
    unsigned slot = slots;
    for (unsigned i = 0; i < slots; ++i) {
        const uint32_t smr = rd(io, SMR(i));
        if (!(smr & VALID)) {
            if (slot == slots) slot = i;
            continue;
        }
        const uint32_t s2cr = rd(io, S2CR(i));
        if (!(s2cr >> 16 & 3u) && (s2cr & 255u) < d->banks) used[s2cr & 255u] = 1;
        if (!((smr ^ AIPA_SID_AP) & 0x7fffu & ~(smr >> 16))) return AipaSmmuMapped;
    }
    if (slot == slots) return AipaSmmuNoSlot;

    for (unsigned i = 1; i < d->banks - AIPA_SMMU_RESERVED_TOP && !d->bank; ++i) {
        const uint32_t cb = (d->pages + i) * 4096u;
        if (!used[i] && !rd(io, 0x1000u + 4u * i) && !rd(io, 0x1800u + 4u * i) && !(rd(io, cb) & 1u) && !(rd(io, cb + 0x58u) & FSR_FAULTS))
            d->bank = i;
    }
    if (!d->bank) return AipaSmmuNoBank;
    for (unsigned asid = 1; asid < 256u && !d->asid; ++asid) {
        int taken = 0;
        for (unsigned i = 0; i < d->banks && !taken; ++i) {
            const uint32_t cb = (d->pages + i) * 4096u;
            if (used[i] || (rd(io, cb) & 1u)) taken = rd(io, cb + 0x24u) >> 16 == asid || rd(io, cb + 0x2cu) >> 16 == asid;
        }
        if (!taken) d->asid = asid;
    }
    if (!d->asid) return AipaSmmuNoAsid;
    d->slot = slot;
    return 0;
}

void aipa_smmu_unroute(const struct aipa_smmu_io *io, struct aipa_smmu_domain *d)
{
    wr(io, S2CR(d->slot), 2u << 16); /* fault */
    wr(io, SMR(d->slot), 0);
    d->routed = 0;
}

int aipa_smmu_route(const struct aipa_smmu_io *io, struct aipa_smmu_domain *d)
{
    if (rd(io, SMR(d->slot)) & VALID) return AipaSmmuMapped;
    wr(io, S2CR(d->slot), d->bank);
    if (rd(io, S2CR(d->slot)) == d->bank) {
        wr(io, SMR(d->slot), VALID | AIPA_SID_AP);
        if (rd(io, SMR(d->slot)) == (VALID | AIPA_SID_AP)) {
            d->routed = 1;
            return 0;
        }
    }
    aipa_smmu_unroute(io, d);
    return AipaSmmuReadback;
}

int aipa_smmu_ranges(ArmSmmu4KRange out[3], unsigned output_bits, uint64_t arena_pa, uint32_t arena_bytes, uint32_t smem_pa)
{
    if (output_bits < 36u || output_bits > 48u || !arena_pa || !arena_bytes || ((arena_pa | arena_bytes) & 4095u) ||
        arena_bytes > 0x20000000u || arena_pa > (UINT64_C(1) << output_bits) - arena_bytes || (smem_pa & 7u) ||
        smem_pa < AIPA_SMEM_BASE || smem_pa > AIPA_SMEM_BASE + AIPA_SMEM_WINDOW - AIPA_SMEM_SIZE)
        return -1;
    if (arena_pa < AIPA_SMEM_BASE + AIPA_SMEM_WINDOW && arena_pa + arena_bytes > AIPA_SMEM_BASE) return -1;
    const unsigned rw = ArmSmmu4KRead | ArmSmmu4KWrite;
    const uint32_t first = smem_pa & ~4095u, end = (smem_pa + AIPA_SMEM_SIZE + 4095u) & ~4095u;
    const ArmSmmu4KRange r[3] = {
        { AIPA_IMEM, AIPA_IMEM, AIPA_IMEM_SIZE, rw, 0, 2 },
        { AIPA_IOVA, arena_pa, arena_bytes, rw, 1, 3 },
        { first, first, end - first, rw, 0, 2 },
    };
    for (unsigned i = 0; i < 3; ++i) out[i] = r[i];
    return 0;
}
