/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ModemRmtfs.h"
#include "QcomQrtr.h"
#include <string.h>

enum {MsgOpen = 1, MsgClose = 2, MsgIovec = 3, MsgAlloc = 4, MsgDevError = 5, MsgForceSync = 6};
enum {ErrInvalid = 0x30, ErrNotSupported = 0x5e};
#define SECTOR 512u
#define ENTRY 12u   /* first sector, offset in the shared buffer, sectors */

static uint32_t le32(const uint8_t *p) {return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put(uint8_t *p, uint64_t v, unsigned n) {while (n--) {*p++ = (uint8_t)v; v >>= 8;}}

static void order(void)
{
#if defined(__aarch64__) && defined(KERNEL)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

int modem_rmtfs_init(ModemRmtfs *r, ModemEfs *efs, volatile uint8_t *shared, uint32_t shared_pa, uint32_t shared_size, uint32_t node)
{
    memset(r, 0, sizeof *r);
    if (!efs || !efs->complete || !shared || ((uintptr_t)shared & 7) || !shared_size || (shared_size % SECTOR) ||
        shared_pa > UINT32_MAX - shared_size) return -1;
    r->efs = efs; r->shared = shared; r->shared_pa = shared_pa; r->shared_size = shared_size; r->node = node;
    return 0;
}

/* The request's entries; run = 0 only checks. The buffer is mapped non-cacheable: aligned 8-byte accesses only. */
static int iovec(ModemRmtfs *r, uint32_t file, int write, const uint8_t *entries, uint32_t count, int run)
{
    uint8_t *data = r->efs->file[file].data;
    const uint64_t size = r->efs->file[file].size;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *e = entries + i * ENTRY;
        const uint64_t at = (uint64_t)le32(e) * SECTOR, bytes = (uint64_t)le32(e + 8) * SECTOR;
        uint64_t off = le32(e + 4);
        if (off >= r->shared_pa) off -= r->shared_pa;   /* modems send either the address or the offset */
        if (at > size || bytes > size - at || off > r->shared_size || bytes > r->shared_size - off || (off & 7)) return -1;
        if (!run) continue;
        for (uint64_t k = 0; k < bytes; k += 8) {
            volatile uint64_t *s = (volatile uint64_t *)(volatile void *)(r->shared + off + k);
            uint64_t v;
            if (write) {v = *s; memcpy(data + at + k, &v, 8);}
            else {memcpy(&v, data + at + k, 8); *s = v;}
        }
        if (write) {r->writes++; r->written_bytes += bytes;}
        else {r->reads++; r->read_bytes += bytes;}
    }
    return 0;
}

uint32_t modem_rmtfs_serve(ModemRmtfs *r, uint32_t node, const uint8_t *request, uint32_t length, uint8_t *out, uint32_t capacity)
{
    QcomQmiMessage m;
    uint32_t n = 0, error = 0;
    if (!r->efs || !r->efs->complete || capacity < MODEM_RMTFS_ANSWER || qcom_qmi_parse(request, length, &m) || m.type != QCOM_QMI_REQUEST) return 0;
    r->requests++;
    uint8_t *extra = out + QCOM_QMI_HEADER + 7;
    uint32_t extra_bytes = 0;
    if (node != r->node) {
        error = ErrInvalid;
    } else switch (m.message) {
    case MsgOpen: {
        const uint8_t *path = qcom_qmi_tlv(&m, 1, &n);
        error = ErrInvalid;
        if (path && n && !path[n - 1]) --n;
        for (uint32_t i = 0; path && i < MODEM_EFS_FILES; ++i) {
            const char *want = r->efs->file[i].path;
            if (n != strlen(want) || memcmp(path, want, n)) continue;
            r->open[i] = 1;
            r->opens++;
            error = 0;
            extra[0] = 0x10; put(extra + 1, 4, 2); put(extra + 3, i + 1, 4); extra_bytes = 7;
        }
        break;
    }
    case MsgClose: {
        const uint8_t *id = qcom_qmi_tlv(&m, 1, &n);
        const uint32_t caller = id && n == 4 ? le32(id) : 0;
        if (!caller || caller > MODEM_EFS_FILES || !r->open[caller - 1]) error = ErrInvalid;
        else r->open[caller - 1] = 0;
        break;
    }
    case MsgIovec: {
        uint32_t id_n = 0, dir_n = 0;
        const uint8_t *id = qcom_qmi_tlv(&m, 1, &id_n), *dir = qcom_qmi_tlv(&m, 2, &dir_n), *list = qcom_qmi_tlv(&m, 3, &n);
        const uint32_t caller = id && id_n == 4 ? le32(id) : 0;
        error = ErrInvalid;
        if (!caller || caller > MODEM_EFS_FILES || !r->open[caller - 1] || !dir || dir_n != 1 || dir[0] > 1 || !list || !n ||
            (n - 1) / ENTRY < list[0]) break;
        if (iovec(r, caller - 1, dir[0], list + 1, list[0], 0)) break;
        order();
        iovec(r, caller - 1, dir[0], list + 1, list[0], 1);
        order();
        error = 0;
        break;
    }
    case MsgAlloc: {
        const uint8_t *want = qcom_qmi_tlv(&m, 2, &n);   /* caller id, size: the one buffer serves everyone */
        if (want && (n != 4 || le32(want) > r->shared_size)) {error = ErrInvalid; break;}
        extra[0] = 0x10; put(extra + 1, 8, 2); put(extra + 3, r->shared_pa, 8); extra_bytes = 11;
        break;
    }
    case MsgDevError:
        extra[0] = 0x10; put(extra + 1, 4, 2); put(extra + 3, 0, 4); extra_bytes = 7;
        break;
    case MsgForceSync:   /* nothing to sync: writes are complete in RAM and go no further */
        break;
    default:
        error = ErrNotSupported;
        break;
    }
    if (error) r->refused++;
    out[0] = QCOM_QMI_RESPONSE;
    put(out + 1, m.transaction, 2);
    put(out + 3, m.message, 2);
    put(out + 5, 7 + extra_bytes, 2);
    out[7] = 2; put(out + 8, 4, 2); put(out + 10, error ? 1 : 0, 2); put(out + 12, error, 2);
    return QCOM_QMI_HEADER + 7 + extra_bytes;
}
