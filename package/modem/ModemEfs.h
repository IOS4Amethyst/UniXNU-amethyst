/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The RAM copy of modemst1, modemst2, fsg and fsc. The source has two operations, find and read; there is no write operation to call, here
 * or in the storage driver behind it (drivers/NativeUfs/ProtectedRead.h), and nothing keeps the source after the copy is made. Everything the
 * modem writes changes this copy only and is gone at the next boot. */
#ifndef AMETHYST_MODEM_EFS_H
#define AMETHYST_MODEM_EFS_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define MODEM_EFS_FILES 4u
#define MODEM_EFS_MAX_BYTES (16u << 20)
#define MODEM_EFS_CHUNK 65536u

typedef struct {
    void *context;
    int (*find)(void *context, const char *partition, uint64_t *bytes);                    /* a handle, or negative */
    int (*read)(void *context, int handle, uint64_t offset, void *to, uint32_t bytes);     /* 0 on success */
    void *(*allocate)(void *context, uint32_t bytes);
    void (*release)(void *context, void *memory, uint32_t bytes);
} ModemEfsSource;

typedef struct {
    struct {const char *path; uint8_t *data; uint32_t size;} file[MODEM_EFS_FILES];  /* path: the name the modem opens */
    uint8_t complete;   /* set last, only when all four were read twice with equal bytes */
} ModemEfs;

enum {ModemEfsOk = 0, ModemEfsMissing = -30, ModemEfsSize = -31, ModemEfsMemory = -32, ModemEfsRead = -33, ModemEfsChanged = -34, ModemEfsBlank = -35};
/* On any failure everything is released and the copy stays incomplete. *failed: the partition's index. */
int modem_efs_copy(ModemEfs *efs, const ModemEfsSource *source, uint32_t *failed);
/* Clears and frees the copy. */
void modem_efs_drop(ModemEfs *efs, const ModemEfsSource *source);
#ifdef __cplusplus
}
#endif
#endif
