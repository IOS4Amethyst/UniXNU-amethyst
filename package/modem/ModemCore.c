/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ModemCore.h"

void modem_core_init(ModemCore *c, uint32_t limit)
{
    *c = (ModemCore){0};
    c->limit = limit > ModemStable ? ModemStable : limit;
}

int modem_core_done(ModemCore *c, int stage)
{
    if (c->stage < 0 || c->fatal || stage <= 0 || stage > ModemStable || stage != c->stage + 1) return 0;
    if (stage == ModemStarted && !modem_may_start(c)) {modem_core_fail(c, stage, -1); return 0;}
    c->stage = stage;
    switch (stage) {
    case ModemFirmware: c->image_ok = 1; break;
    case ModemEfsCopied: c->efs_ok = 1; break;
    case ModemSmem: c->smem_ok = 1; break;
    case ModemMetadata: c->memory_ok = 1; break;
    case ModemRmtfsMemory: c->rmtfs_ok = 1; break;
    case ModemRails: c->rails_ok = 1; break;
    case ModemLoaded: c->loaded_ok = 1; break;
    case ModemStarted: c->running = 1; return 1;  /* ready is always awaited */
    default: break;
    }
    return (uint32_t)stage < c->limit;
}

void modem_core_fail(ModemCore *c, int stage, int error)
{
    if (c->stage < 0) return;   /* the first failure stays */
    c->stage = -stage;
    c->error = error;
}

int modem_may_start(const ModemCore *c)
{
    return c->limit >= ModemStarted && c->stage == ModemLoaded && c->image_ok && c->efs_ok && c->smem_ok && c->memory_ok && c->rmtfs_ok &&
           c->rails_ok && c->loaded_ok && !c->running && !c->fatal;
}

int modem_core_brief(const ModemCore *c) {return c->limit < ModemServed;}

uint32_t modem_core_slave(ModemCore *c, uint32_t value)
{
    uint32_t events = 0;
    if (!c->running) return 0;
    c->slave = value;
    if ((value & 1u) && !c->fatal && !c->stopping) {c->fatal = 1; return ModemEventFatal;}
    if (c->fatal) return 0;
    if ((value & 2u) && !c->ready) {c->ready = 1; events |= ModemEventReady;}
    if ((value & 4u) && !c->handed_over) {c->handed_over = 1; events |= ModemEventHandover;}
    if ((value & (1u << 3 | 1u << 7)) && c->stopping == 1) {c->stopping = 2; events |= ModemEventStopped;}
    return events;
}

int modem_image_check(const QcomMdtImage *image, uint64_t base, uint64_t size, uint64_t metadata_capacity)
{
    if (image->hash < 0 || (uint32_t)image->hash >= image->count) return ModemImageMetadata;
    const uint64_t hash = image->segment[image->hash].file_size;
    /* each bound alone first: the sum of two values from the file could wrap */
    if (!hash || !image->header_size || image->header_size > metadata_capacity || hash > metadata_capacity ||
        qcom_mdt_metadata_size(image) > metadata_capacity) return ModemImageMetadata;
    if (image->max_address <= image->min_address || image->max_address - image->min_address > size ||
        image->max_address > UINT64_MAX - 0xfff || qcom_mdt_span(image) > size) return ModemImageSpan;
    if (!image->relocatable && (image->min_address < base || image->max_address - base > size)) return ModemImageSpan;
    for (uint32_t i = 0; i < image->count; ++i) {
        uint64_t at;
        if (!image->segment[i].load) continue;
        if (image->segment[i].file_size > image->segment[i].memory_size || qcom_mdt_place(image, i, base, size, &at)) return ModemImagePlace;
        for (uint32_t j = 0; j < i; ++j) {
            const QcomMdtSegment *a = &image->segment[i], *b = &image->segment[j];
            if (b->load && a->address < b->address + b->memory_size && b->address < a->address + a->memory_size) return ModemImageOverlap;
        }
    }
    return ModemImageOk;
}

int64_t rail_votes_set(RailVotes *v, const char *name, uint32_t client, uint32_t level)
{
    uint32_t n = 0, i, highest = 0;
    while (name && n < 8 && name[n]) ++n;
    if (!n || n == 8 || client >= RAIL_CLIENTS) return -1;
    for (i = 0; i < v->count; ++i) {
        uint32_t k = 0;
        while (k <= n && v->rail[i].name[k] == name[k]) ++k;
        if (k > n) break;
    }
    if (i == v->count) {
        if (i == RAIL_NAMES) return -1;
        for (uint32_t k = 0; k <= n; ++k) v->rail[i].name[k] = name[k];
        v->count++;
    }
    v->rail[i].level[client] = level;
    for (uint32_t k = 0; k < RAIL_CLIENTS; ++k) if (v->rail[i].level[k] > highest) highest = v->rail[i].level[k];
    return highest;
}

int modem_radio_want(const ModemCore *c, int allowed, int mode)
{
    if (!c->running || c->fatal || c->stopping) return -1;
    const int want = allowed == 1 && c->stage == ModemStable ? 0 : 1;
    return mode == want ? -1 : want;
}

int modem_radio_blocked(uint32_t service, const uint8_t *m, uint32_t length)
{
    if (service != 2) return 0;
    if (length < 7) return 1;                             /* not a QMI message: nothing to send to DMS */
    if ((m[3] | m[4] << 8) != 0x2e) return 0;
    if (m[0] != 0 || (uint32_t)(m[5] | m[6] << 8) != length - 7) return 1;
    unsigned modes = 0;
    for (uint32_t at = 7; at < length;) {
        if (length - at < 3) return 1;
        const uint32_t n = m[at + 1] | (uint32_t)m[at + 2] << 8;
        if (n > length - at - 3) return 1;
        if (m[at] == 1) {if (n != 1 || m[at + 3] != 1 || modes++) return 1;}   /* 1: low power */
        at += 3 + n;
    }
    return modes != 1;
}
