/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The modem's own firmware, read in place from the phone's firmware partition (modem_a, else modem_b: a FAT volume): image/modem.mdt with its
 * pieces, and the files the modem asks for by name (image/modem_pr/...). After AdspFirmware.c of UniXNU-sheng. Read only by construction:
 * the source has a find and a read, and only the two names above are ever looked up; modemst1, modemst2, fsg, fsc and persist are not
 * reachable from here. One caller at a time (the modem's thread, or gLock held). */
#ifndef AMETHYST_MODEM_FILES_H
#define AMETHYST_MODEM_FILES_H
#include <stddef.h>
#include <stdint.h>
#include "FatVolume.h"
#include "QcomMdt.h"
#ifdef __cplusplus
extern "C" {
#endif
#define MODEM_FILES_KEPT 512u             /* names kept in memory once asked for */
#define MODEM_FILES_ONE (16u << 20)       /* the largest single file */
#define MODEM_FILES_ALL (48u << 20)       /* all kept files together (image/modem_pr is 32 MiB) */

typedef struct {
    /* 1 when found: the partition's LUN, first 4096-byte block and length in blocks. */
    int (*find)(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks);
    int (*read)(uint32_t lun, uint64_t block, uint32_t blocks, void *to);   /* 1 when read */
    void *(*allocate)(uint32_t bytes);
    void (*release)(void *memory, uint32_t bytes);
} ModemFilesSource;
typedef struct {
    const ModemFilesSource *source;
    uint32_t lun;
    uint64_t first, blocks, cached;       /* cached: the block in block[], UINT64_MAX: none */
    FatVolume volume;
    QcomMdtSplit split;
    FatFile piece[QCOM_MDT_MAX_SEGMENTS];
    struct {char name[160]; uint8_t *data; uint32_t size;} kept[MODEM_FILES_KEPT];
    uint32_t count, bytes;
    uint8_t block[4096];
} ModemFiles;

enum {ModemFilesOk = 0, ModemFilesNoPartition = -40, ModemFilesNotFat = -41, ModemFilesNoImage = -42, ModemFilesPiece = -43, ModemFilesMemory = -44};
int modem_files_open(ModemFiles *f, const ModemFilesSource *source);
/* image/modem.mdt and its modem.bNN; *size is the size of the joined image that modem_files_read reads (QcomMdtRead). */
int modem_files_image(ModemFiles *f, uint64_t *size);
int modem_files_read(void *files, uint64_t offset, void *to, size_t length);
/* A file below image/ ("modem_pr/..."), kept until modem_files_close. 0 when there is none. */
const uint8_t *modem_files_get(ModemFiles *f, const char *name, uint32_t *size);
void modem_files_close(ModemFiles *f);
#ifdef __cplusplus
}
#endif
#endif
