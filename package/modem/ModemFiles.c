/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ModemFiles.h"
#include <string.h>

/* Bytes of the partition: whole blocks straight into to, the ends of a range through the one-block cache. */
static int partition(void *context, uint64_t offset, void *to, size_t length)
{
    ModemFiles *f = context;
    uint8_t *out = to;
    while (length) {
        const uint64_t block = offset / 4096;
        const size_t within = (size_t)(offset % 4096);
        if (block >= f->blocks) return -1;
        if (!within && length >= 4096) {
            uint32_t n = length / 4096 > 256 ? 256 : (uint32_t)(length / 4096);
            if (n > f->blocks - block) return -1;
            if (!f->source->read(f->lun, f->first + block, n, out)) return -1;
            out += (size_t)n * 4096; offset += (uint64_t)n * 4096; length -= (size_t)n * 4096;
            continue;
        }
        if (f->cached != block) {
            f->cached = UINT64_MAX;
            if (!f->source->read(f->lun, f->first + block, 1, f->block)) return -1;
            f->cached = block;
        }
        const size_t take = 4096 - within < length ? 4096 - within : length;
        memcpy(out, f->block + within, take);
        out += take; offset += take; length -= take;
    }
    return 0;
}

int modem_files_open(ModemFiles *f, const ModemFilesSource *source)
{
    static const char *const names[] = {"modem_a", "modem_b"};
    int rc = ModemFilesNoPartition;
    memset(f, 0, sizeof *f);
    f->source = source;
    for (unsigned i = 0; i < 2 && rc; ++i) {
        if (!source->find(names[i], &f->lun, &f->first, &f->blocks) || !f->blocks || f->blocks > UINT32_MAX) continue;
        f->cached = UINT64_MAX;
        rc = fat_mount(&f->volume, f->blocks * 4096, partition, f) ? ModemFilesNotFat : ModemFilesOk;
    }
    if (rc) f->source = 0;
    return rc;
}

static void piece_name(char out[24], unsigned i)
{
    memcpy(out, "image/modem.b00", 16);
    out[13] = (char)('0' + i / 10 % 10);
    out[14] = (char)('0' + i % 10);
}

int modem_files_image(ModemFiles *f, uint64_t *size)
{
    FatFile head;
    char path[24];
    if (!f->source) return ModemFilesNoPartition;
    if (fat_open(&f->volume, "image/modem.mdt", &head) || head.directory || head.size < 52 || head.size > 1024 * 1024) return ModemFilesNoImage;
    uint8_t *bytes = f->source->allocate(head.size);
    if (!bytes) return ModemFilesMemory;
    int rc = fat_read(&f->volume, &head, 0, bytes, head.size) || qcom_mdt_split(&f->split, bytes, head.size) ? ModemFilesNoImage : ModemFilesOk;
    f->source->release(bytes, head.size);
    /* the headers are the start of modem.mdt; every other piece is its own file */
    if (!rc && f->split.piece[0].size > head.size) rc = ModemFilesPiece;
    f->piece[0] = head;
    for (unsigned i = 1; !rc && i < f->split.count; ++i) {
        if (!f->split.piece[i].size) continue;
        piece_name(path, i);
        if (i > 99 || fat_open(&f->volume, path, &f->piece[i]) || f->piece[i].directory || f->piece[i].size < f->split.piece[i].size) rc = ModemFilesPiece;
    }
    if (rc) memset(&f->split, 0, sizeof f->split);
    else *size = f->split.size;
    return rc;
}

static int piece(void *context, unsigned i, uint64_t offset, void *to, size_t length)
{
    ModemFiles *f = context;
    return i < QCOM_MDT_MAX_SEGMENTS ? fat_read(&f->volume, &f->piece[i], offset, to, length) : -1;
}
int modem_files_read(void *files, uint64_t offset, void *to, size_t length)
{
    ModemFiles *f = files;
    return f->source && f->split.count && !qcom_mdt_split_read(&f->split, piece, f, offset, to, length) ? 0 : -1;
}

static char lower(char c) {return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;}
const uint8_t *modem_files_get(ModemFiles *f, const char *name, uint32_t *size)
{
    char path[sizeof f->kept[0].name + 6] = "image/";
    size_t n = 0;
    if (!f->source) return 0;
    for (; name[n]; ++n) {
        if (n + 1 >= sizeof f->kept[0].name) return 0;
        path[6 + n] = lower(name[n]);
    }
    path[6 + n] = 0;
    if (!n) return 0;
    for (uint32_t i = 0; i < f->count; ++i)
        if (!memcmp(f->kept[i].name, path + 6, n + 1)) {*size = f->kept[i].size; return f->kept[i].data;}
    FatFile file;
    if (f->count == MODEM_FILES_KEPT || fat_open(&f->volume, path, &file) || file.directory || file.size > MODEM_FILES_ONE ||
        file.size > MODEM_FILES_ALL - f->bytes) return 0;
    if (!file.size) {*size = 0; return f->block;}   /* an empty file is there, unlike a missing one */
    uint8_t *data = f->source->allocate(file.size);
    if (!data) return 0;
    if (fat_read(&f->volume, &file, 0, data, file.size)) {f->source->release(data, file.size); return 0;}
    memcpy(f->kept[f->count].name, path + 6, n + 1);
    f->kept[f->count].data = data;
    f->kept[f->count++].size = file.size;
    f->bytes += file.size;
    *size = file.size;
    return data;
}

void modem_files_close(ModemFiles *f)
{
    for (uint32_t i = 0; f->source && i < f->count; ++i) f->source->release(f->kept[i].data, f->kept[i].size);
    f->count = f->bytes = 0;
    f->source = 0;
}
