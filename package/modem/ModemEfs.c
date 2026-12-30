/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ModemEfs.h"
#include <string.h>

static const char *const kPartition[MODEM_EFS_FILES] = {"modemst1", "modemst2", "fsg", "fsc"};
static const char *const kPath[MODEM_EFS_FILES] = {"/boot/modem_fs1", "/boot/modem_fs2", "/boot/modem_fsg", "/boot/modem_fsc"};

static int blank(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 1; i < n; ++i) if (p[i] != p[0]) return 0;
    return p[0] == 0 || p[0] == 0xff;
}

void modem_efs_drop(ModemEfs *efs, const ModemEfsSource *s)
{
    efs->complete = 0;
    for (uint32_t i = 0; i < MODEM_EFS_FILES; ++i) {
        if (!efs->file[i].data) continue;
        memset(efs->file[i].data, 0, efs->file[i].size);
        s->release(s->context, efs->file[i].data, efs->file[i].size);
        efs->file[i].data = 0;
        efs->file[i].size = 0;
    }
}

static int copy_one(ModemEfs *efs, uint32_t i, const ModemEfsSource *s, uint8_t *again)
{
    uint64_t bytes = 0;
    const int handle = s->find(s->context, kPartition[i], &bytes);
    if (handle < 0) return ModemEfsMissing;
    if (!bytes || (bytes & 4095) || bytes > MODEM_EFS_MAX_BYTES) return ModemEfsSize;
    const uint32_t size = (uint32_t)bytes;
    uint8_t *data = s->allocate(s->context, size);
    if (!data) return ModemEfsMemory;
    efs->file[i].path = kPath[i];
    efs->file[i].data = data;
    efs->file[i].size = size;
    for (uint32_t at = 0; at < size;) {
        const uint32_t n = size - at < MODEM_EFS_CHUNK ? size - at : MODEM_EFS_CHUNK;
        if (s->read(s->context, handle, at, data + at, n)) return ModemEfsRead;
        at += n;
    }
    /* A second pass over the whole partition, after the first is complete, compared byte for byte. */
    for (uint32_t at = 0; at < size;) {
        const uint32_t n = size - at < MODEM_EFS_CHUNK ? size - at : MODEM_EFS_CHUNK;
        memset(again, 0xa5, n);
        if (s->read(s->context, handle, at, again, n)) return ModemEfsRead;
        if (memcmp(again, data + at, n)) return ModemEfsChanged;
        at += n;
    }
    return ModemEfsOk;
}

int modem_efs_copy(ModemEfs *efs, const ModemEfsSource *s, uint32_t *failed)
{
    int rc = ModemEfsOk;
    memset(efs, 0, sizeof *efs);
    *failed = 0;
    uint8_t *again = s->allocate(s->context, MODEM_EFS_CHUNK);
    if (!again) return ModemEfsMemory;
    for (uint32_t i = 0; !rc && i < MODEM_EFS_FILES; ++i) {
        *failed = i;
        rc = copy_one(efs, i, s, again);
    }
    memset(again, 0, MODEM_EFS_CHUNK);
    s->release(s->context, again, MODEM_EFS_CHUNK);
    /* Reads that "work" but return nothing: a phone that has booted Android has data in fsg or in one of the two modemst. */
    if (!rc && blank(efs->file[0].data, efs->file[0].size) && blank(efs->file[1].data, efs->file[1].size) &&
        blank(efs->file[2].data, efs->file[2].size)) rc = ModemEfsBlank;
    if (rc) {modem_efs_drop(efs, s); return rc;}
    efs->complete = 1;
    return ModemEfsOk;
}
