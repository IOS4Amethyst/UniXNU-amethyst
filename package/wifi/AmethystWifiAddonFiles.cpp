// SPDX-License-Identifier: BSD-2-Clause
// amethyst: the WPSS and WLAN firmware files from the GPU add-on (addon-trustcache.py: wpss.mdt and wpss.bNN, bdwlan.*, regdb.bin from
// NON-HLOS.bin image/qca6750, zlib stored blocks) in place of asteroids' firmware-partition reader (AdspFirmware.c: sheng_fw_* and
// asteroids_modem_*), which reads the phone's modem partition through its UFS driver. The callers are unchanged: WpssProbe.cpp opens
// "modem:qca6750/wpss" (or "modem:wpss"), AsteroidsWifi.cpp asks for "image/qca6750/<name>" and lists "image/qca6750". Only the last path
// component names the add-on file. Nothing is read from storage; the add-on is already in RAM.
#include <IOKit/IOLib.h>
#include <sys/errno.h>
extern "C" {
#include "QcomMdt.h"
int sheng_fw_open(const char *path, void **handle, uint64_t *size);
int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void sheng_fw_close(void *handle);
int asteroids_modem_file(const char *path, uint8_t **data, size_t *size);
int asteroids_modem_list(const char *path, char *out, size_t cap);
}
extern "C" int native_ram_block_gpu_addon(const uint8_t **data, uint64_t *bytes) __attribute__((weak_import));   // NativeRamBlock.cpp

namespace {
// "NGPUADD2", u32 count, u32 0, u64 total; per file u32 path bytes (with NUL), u32 mode, u64 size, u64 packed size, the path and the zlib
// data, each padded to 8.
struct Entry {const char *name; const uint8_t *z; uint64_t packed, size;};
template <typename F> bool walk(F visit) {
    const uint8_t *blob = nullptr;
    uint64_t total = 0;
    if (!native_ram_block_gpu_addon || !native_ram_block_gpu_addon(&blob, &total) || !blob) return false;
    if (total < 24 || memcmp(blob, "NGPUADD2", 8)) return false;
    uint32_t count;
    uint64_t declared;
    memcpy(&count, blob + 8, 4);
    memcpy(&declared, blob + 16, 8);
    if (declared != total) return false;
    uint64_t at = 24;
    for (uint32_t i = 0; i < count; ++i) {
        if (total - at < 24) return false;
        uint32_t nameLen;
        uint64_t size, packed;
        memcpy(&nameLen, blob + at, 4);
        memcpy(&size, blob + at + 8, 8);
        memcpy(&packed, blob + at + 16, 8);
        at += 24;
        const uint64_t namePad = (nameLen + 7ull) & ~7ull, dataPad = (packed + 7ull) & ~7ull;
        if (!nameLen || namePad > total - at || dataPad > total - at - namePad) return false;
        const char *name = reinterpret_cast<const char *>(blob + at);
        if (strnlen(name, nameLen) != nameLen - 1) return false;
        if (visit(Entry{name, blob + at + namePad, packed, size})) return true;
        at += namePad + dataPad;
    }
    return false;
}
bool find(const char *name, Entry &out) {
    return walk([&](const Entry &e) {if (strcmp(e.name, name)) return false; out = e; return true;});
}
// A zlib stream of stored blocks (level 0) copied out; false for anything else or a size mismatch.
bool unstore(const Entry &f, uint8_t *to, uint64_t capacity) {
    const uint8_t *z = f.z;
    const uint64_t n = f.packed;
    if (f.size > capacity || n < 2 || (z[0] & 0x0f) != 8 || ((z[0] << 8) | z[1]) % 31 || (z[1] & 0x20)) return false;
    uint64_t at = 2, done = 0;
    for (;;) {
        if (n - at < 5) return false;
        const uint8_t h = z[at];
        if (h & ~1u) return false;
        const uint32_t len = z[at + 1] | z[at + 2] << 8, nlen = z[at + 3] | z[at + 4] << 8;
        if ((len ^ nlen) != 0xffff || n - at - 5 < len || f.size - done < len) return false;
        memcpy(to + done, z + at + 5, len);
        done += len;
        at += 5 + len;
        if (h & 1) break;
    }
    return done == f.size;
}
// The add-on's copy of a file, on the heap (IOMallocData; *bytes its size). 0, ENOENT or EFTYPE (not stored), ENOMEM.
int load(const char *name, uint8_t **data, uint64_t *bytes) {
    Entry e;
    *data = nullptr;
    *bytes = 0;
    if (!find(name, e)) return ENOENT;
    if (!e.size || e.size > 64ull * 1024 * 1024) return EFTYPE;
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData((vm_size_t)e.size));
    if (!copy) return ENOMEM;
    if (!unstore(e, copy, e.size)) {IOFreeData(copy, (vm_size_t)e.size); return EFTYPE;}
    *data = copy;
    *bytes = e.size;
    return 0;
}
const char *base(const char *path) {
    const char *b = path;
    for (const char *c = path; *c; ++c) if (*c == '/') b = c + 1;
    return b;
}

// A split image NAME.mdt (its start: the ELF and program headers) and NAME.bNN, each piece kept whole for the open.
struct Image {
    QcomMdtSplit split;
    uint8_t *piece[QCOM_MDT_MAX_SEGMENTS];
    uint64_t bytes[QCOM_MDT_MAX_SEGMENTS];
};
void freeImage(Image *m) {
    for (unsigned i = 0; i < QCOM_MDT_MAX_SEGMENTS; ++i) if (m->piece[i]) IOFreeData(m->piece[i], (vm_size_t)m->bytes[i]);
    IOFreeType(m, Image);
}
int pieceRead(void *context, unsigned piece, uint64_t offset, void *to, size_t length) {
    const Image *m = static_cast<const Image *>(context);
    if (piece >= QCOM_MDT_MAX_SEGMENTS || !m->piece[piece] || offset > m->bytes[piece] || length > m->bytes[piece] - offset) return EIO;
    memcpy(to, m->piece[piece] + offset, length);
    return 0;
}
}  // namespace

int sheng_fw_open(const char *path, void **handle, uint64_t *size) {
    if (strncmp(path, "modem:", 6)) return ENOENT;
    const char *name = base(path + 6);
    char file[48];
    Image *m = IOMallocType(Image);
    snprintf(file, sizeof file, "%s.mdt", name);
    int rc = load(file, &m->piece[0], &m->bytes[0]);
    if (rc == ENOENT) {snprintf(file, sizeof file, "%s.b00", name); rc = load(file, &m->piece[0], &m->bytes[0]);}
    if (!rc && qcom_mdt_split(&m->split, m->piece[0], (size_t)m->bytes[0])) rc = EFTYPE;
    if (!rc && m->split.piece[0].size > m->bytes[0]) rc = EFTYPE;
    for (unsigned i = 1; !rc && i < m->split.count; ++i) {
        if (!m->split.piece[i].size) continue;
        snprintf(file, sizeof file, "%s.b%02u", name, i);
        rc = load(file, &m->piece[i], &m->bytes[i]);
        if (!rc && m->bytes[i] < m->split.piece[i].size) rc = EFTYPE;
    }
    if (rc) {freeImage(m); return rc;}
    *handle = m;
    *size = m->split.size;
    return 0;
}

int sheng_fw_read(void *handle, uint64_t offset, void *to, size_t length) {
    Image *m = static_cast<Image *>(handle);
    return qcom_mdt_split_read(&m->split, pieceRead, m, offset, to, length) ? EIO : 0;
}

void sheng_fw_close(void *handle) {
    if (handle) freeImage(static_cast<Image *>(handle));
}

// A whole file (the caller keeps *data for the boot): ENOENT when the add-on has no such name.
int asteroids_modem_file(const char *path, uint8_t **data, size_t *size) {
    uint64_t bytes = 0;
    const int rc = load(base(path), data, &bytes);
    *size = (size_t)bytes;
    return rc;
}

// The add-on's firmware names, space separated, for image/qca6750 (the log's file list); image/ itself is not there.
int asteroids_modem_list(const char *path, char *out, size_t cap) {
    if (!cap) return EINVAL;
    out[0] = 0;
    if (strcmp(path, "image/qca6750")) return ENOENT;
    size_t at = 0;
    const bool any = walk([&](const Entry &e) {
        if (strchr(e.name, '/')) return false;
        const size_t n = strlen(e.name);
        if (at + n + 2 > cap) return true;
        if (at) out[at++] = ' ';
        memcpy(out + at, e.name, n);
        at += n;
        out[at] = 0;
        return false;
    });
    (void)any;
    return at ? 0 : ENOENT;
}
