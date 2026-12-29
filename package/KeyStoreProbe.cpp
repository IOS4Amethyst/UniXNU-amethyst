// SPDX-License-Identifier: BSD-2-Clause-Patent
// Mutually exclusive offline probes: unchanged target keystore loading, or
// ephemeral notification-only service. Neither supplies keys or unlock state.
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSKext.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include "NativeKeyStoreKeybagFile.h"
extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_keyevents_static_init(void) __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
extern "C" IOService *native_keyevents_allocate(void);
// The Data volume the kernel mounted itself: stage 4 and status 0 once it is there.
extern "C" volatile dev_t native_owner_data_device __attribute__((weak_import));
extern "C" volatile int native_owner_data_stage __attribute__((weak_import));
extern "C" volatile int native_owner_data_status __attribute__((weak_import));
extern "C" int32_t native_aks_keybag_load_slots(const uint8_t *slot0, const uint8_t *slot1) __attribute__((weak_import));
extern "C" bool amethyst_chosen_u32(const char *name, uint32_t *value) __attribute__((weak_import));   // AmethystChosen.cpp
// Bound by symbol: copyin() is a macro in libkern/copyio.h.
extern "C" int amethyst_xnu_copyin(uint64_t from, void *to, size_t bytes) __asm__("_copyin");
extern "C" {
volatile uint32_t native_keyevents_stage, native_keyevents_refused_opens;
volatile int native_keyevents_status = -1;
volatile uint64_t native_keyevents_service;
void native_keyevents_open_refused(void) {
    native_keyevents_refused_opens = native_keyevents_refused_opens + 1;
}
// sheng-aks=1: the owned AppleKeyStore answers the state queries (no passcode, nothing locked); counters feed the diagnostic
// page's extension rows (slots 0-1): opens/calls, then selector:count per selector seen ('e' = the last answer was an error).
extern char boot_progress_ext[8][48];
volatile uint32_t native_aks_opens, native_aks_calls;
static constexpr unsigned kAksSelectors = 176;     // libaks uses numbers up to 160
static volatile uint32_t aks_count[kAksSelectors], aks_failed[kAksSelectors];
static volatile int32_t aks_rc[kAksSelectors];     // the last failure
static volatile bool aks_last_failed[kAksSelectors];
bool native_aks_state_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 0;
        cached = PE_parse_boot_argn("sheng-aks", &value, sizeof(value)) && value == 1;
    }
    return cached == 1;
}
// sheng-aks-sls=<n> overrides the reported lock state (default 0 = unlocked; 3 = MobileKeyBag's "no passcode").
uint32_t native_aks_lock_state(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 0;
        if (!PE_parse_boot_argn("sheng-aks-sls", &value, sizeof(value)) || value > 7) value = 0;
        cached = (int)value;
    }
    return (uint32_t)cached;
}
static void aks_publish(void) {
    // Slot 0: counters; slot 1: selector:count tokens ('e' = the last answer was an error). Slots 2-3 belong to the Data store.
    char row[48];
    unsigned used = 0;
    row[0] = 0;
    for (unsigned sel = 0; sel < kAksSelectors; ++sel) {
        if (!aks_count[sel]) continue;
        char token[16];
        int n = snprintf(token, sizeof token, "%u:%u%s ", sel, aks_count[sel], aks_last_failed[sel] ? "e" : "");
        if (n <= 0 || used + (unsigned)n > 46) break;
        memcpy(row + used, token, (size_t)n + 1);
        used += (unsigned)n;
    }
    char head[48];
    snprintf(head, sizeof head, "AKS opens=%u calls=%u", native_aks_opens, native_aks_calls);
    for (unsigned i = 0; i < 47; ++i) boot_progress_ext[0][i] = head[i] ? head[i] : ' ';
    boot_progress_ext[0][47] = 0;
    unsigned i = 0;
    for (; i < 47 && row[i]; ++i) boot_progress_ext[1][i] = row[i];
    for (; i < 47; ++i) boot_progress_ext[1][i] = ' ';
    boot_progress_ext[1][47] = 0;
}
// The identity that keys software wrapping. Zero when the platform has none, which fails wrapping.
size_t native_aks_device_id(uint8_t *out, size_t capacity) {
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    size_t n = 0;
    if (id && id->getLength() >= 8 && id->getLength() <= capacity) {
        const uint8_t *bytes = static_cast<const uint8_t *>(id->getBytesNoCopy());
        bool nonzero = false;
        for (unsigned i = 0; i < id->getLength(); ++i) { out[i] = bytes[i]; nonzero |= bytes[i] != 0; }
        if (nonzero) n = id->getLength();
    }
    if (chosen) chosen->release();
    return n;
}
// The passcode mode, after UniXNU-sheng's KeyStoreProbe.cpp (693cd76a, 70e201ea, db7a3896; used there on macOS only). Off without /chosen u32
// amethyst-keybag=1. It keeps the passcode's check values in /private/var/.unixnu-aks-keybag-v1, on the Data volume only. ONE WAY: keys saved
// after a passcode is set are wrapped under it, so an image without this switch cannot read them again.
// /chosen u32 amethyst-keybag-reset=1 empties the bag at the start: the way back in after a lost passcode, those keys are lost.
static volatile int32_t aks_keybag_load = 1;       // 1 not tried, 0 loaded or new, else errno (the bag stays closed)
static volatile uint32_t aks_keybag_writes, aks_keybag_write_failed;
static bool aks_switch(const char *name) {
    uint32_t value = 0;
    return amethyst_chosen_u32 && amethyst_chosen_u32(name, &value) && value == 1;
}
int native_aks_keybag_enabled(void) {
    static int cached = -1;
    if (cached < 0) cached = aks_switch("amethyst-keybag");
    return cached;
}
// -1 (not 0) when the switch is unset, so the component's passcode-reset boot argument still answers; the switch only adds to it.
int native_aks_passcode_reset(void) {
    if (native_aks_keybag_enabled() <= 0) return -1;
    static int cached = -1;
    if (cached < 0) cached = aks_switch("amethyst-keybag-reset");
    return cached;
}
static IOLock *volatile aks_keybag_lock_ptr;       // made at the service's start, before any client
void native_aks_keybag_lock(void) {if (aks_keybag_lock_ptr) IOLockLock(aks_keybag_lock_ptr);}
void native_aks_keybag_unlock(void) {if (aks_keybag_lock_ptr) IOLockUnlock(aks_keybag_lock_ptr);}
int native_aks_keybag_copyin(uint64_t from, void *to, size_t bytes) {return to && bytes ? amethyst_xnu_copyin(from, to, bytes) : 0;}
uint64_t native_aks_keybag_now_seconds(void) {
    clock_sec_t seconds = 0;
    clock_nsec_t rest = 0;
    clock_get_system_nanotime(&seconds, &rest);
    return seconds;
}
void *native_aks_keybag_alloc_scratch(size_t bytes) {return bytes && bytes <= (32u << 20) ? IOMallocData(bytes) : nullptr;}
void native_aks_keybag_free_scratch(void *ptr, size_t bytes) {
    if (!ptr) return;
    volatile uint8_t *p = static_cast<volatile uint8_t *>(ptr);
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
    IOFreeData(ptr, bytes);
}
static bool aks_data_ready(void) {
    if (!&native_owner_data_device || !&native_owner_data_stage || !&native_owner_data_status) return false;
    const int stage = __atomic_load_n(&native_owner_data_stage, __ATOMIC_ACQUIRE);       // orders the device read after the stage
    if (stage < 4 || native_owner_data_status != 0) return false;
    return __atomic_load_n(&native_owner_data_device, __ATOMIC_ACQUIRE) != NODEV;
}
struct AksWrite {uint32_t slot; const uint8_t *data; int error; bool done;};
static IOLock *aks_write_lock;
static void aks_write_thread(void *arg, wait_result_t) {
    AksWrite *w = static_cast<AksWrite *>(arg);
    const int error = unixnu::aks_keybag_file::writeSlot(native_owner_data_device, w->slot, w->data);
    IOLockLock(aks_write_lock);
    w->error = error;
    w->done = true;
    IOLockWakeup(aks_write_lock, w, true);
    IOLockUnlock(aks_write_lock);       // w is the waiter's: not touched after this
    thread_terminate(current_thread());
}
bool native_aks_keybag_write_slot(uint32_t slot, const uint8_t data[4096]) {
    // On its own thread: the callers are up to 11 of 16 KB deep in their stack, writeSlot takes 5 KB, and the file system comes on top.
    AksWrite w = {slot, data, EIO, false};
    thread_t thread = THREAD_NULL;
    if (aks_data_ready() && data && slot <= 1 && aks_write_lock && kernel_thread_start(aks_write_thread, &w, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
        IOLockLock(aks_write_lock);
        while (!w.done) IOLockSleep(aks_write_lock, &w, THREAD_UNINT);
        IOLockUnlock(aks_write_lock);
    }
    const bool ok = !w.error;
    if (ok) aks_keybag_writes = aks_keybag_writes + 1; else aks_keybag_write_failed = aks_keybag_write_failed + 1;
    return ok;
}
// Once, at the first client after the Data volume is mounted. Later clients wait for the read, so none sees an empty bag for a full one.
static void aks_keybag_open(void) {
    static volatile uint32_t state;                // 0 not yet, 1 reading, 2 done
    if (native_aks_keybag_enabled() <= 0 || !aks_keybag_lock_ptr || !native_aks_keybag_load_slots || !aks_data_ready()) return;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&state, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        for (unsigned i = 0; i < 500 && __atomic_load_n(&state, __ATOMIC_ACQUIRE) != 2; ++i) IOSleep(10);
        return;
    }
    constexpr size_t bytes = unixnu::aks_keybag::kDualSlotBytes;
    int err = ENOMEM;
    if (uint8_t *both = static_cast<uint8_t *>(IOMallocData(bytes))) {
        memset(both, 0, bytes);
        err = unixnu::aks_keybag_file::loadDualSlots(native_owner_data_device, both);
        if (!err || err == ENOENT) err = native_aks_keybag_load_slots(both, both + unixnu::aks_keybag::kSlotSize);
        native_aks_keybag_free_scratch(both, bytes);
    }
    aks_keybag_load = err;
    __atomic_store_n(&state, 2u, __ATOMIC_RELEASE);
}
void native_aks_opened(void) {
    native_aks_opens = native_aks_opens + 1;
    aks_keybag_open();
    aks_publish();
}
void native_aks_call(uint32_t selector, int32_t result) {
    native_aks_calls = native_aks_calls + 1;
    if (selector < kAksSelectors) {
        aks_count[selector] = aks_count[selector] + 1;
        aks_last_failed[selector] = result != 0;
        if (result) { aks_failed[selector] = aks_failed[selector] + 1; aks_rc[selector] = result; }
    }
    aks_publish();
}
// The keystore's lock state changed: Apple's keystore tells its listeners with these messages; the argument is the bag's handle, 0 = the device's.
static volatile uint32_t aks_events, aks_event_last;
void native_aks_state_event(uint32_t message) {
    IOService *service = reinterpret_cast<IOService *>(native_keyevents_service);   // never freed
    if (!service) return;
    __atomic_add_fetch(&aks_events, 1u, __ATOMIC_RELAXED);
    aks_event_last = message;
    (void)service->messageClients(message, nullptr);
}
extern "C" volatile int amethyst_user_session_status;   // BootWatchdogPolicy.c: usermanagerd's session file, 0 = there
static volatile int sep_node;                      // sep= in the row: 0 off, 1 waiting for the boot tasks, 2 there, negative: failed; then when, in ms
static volatile uint32_t sep_node_ms;
// The [keystore] row (BootLog.c): selector:calls, and for refused calls /number(last result).
int amethyst_keystore_row(char *row, size_t size) {
    if (!native_aks_calls) return 0;
    int n = snprintf(row, size, "[keystore] opens=%u calls=%u", native_aks_opens, native_aks_calls);
    if (native_aks_keybag_enabled() > 0 && n > 0 && size_t(n) < size)
        n += snprintf(row + n, size - n, " bag=%x us=%d sep=%d/%u writes=%u/%u ev=%u(%x)", (uint32_t)aks_keybag_load, amethyst_user_session_status, sep_node, sep_node_ms, aks_keybag_writes, aks_keybag_write_failed, aks_events, aks_event_last);
    for (unsigned sel = 0; sel < kAksSelectors && n > 0 && size_t(n) + 40 < size; ++sel) {
        if (!aks_count[sel]) continue;
        n += snprintf(row + n, size - n, " %u:%u", sel, aks_count[sel]);
        if (aks_failed[sel]) n += snprintf(row + n, size - n, "/%u(%x)", aks_failed[sel], (uint32_t)aks_rc[sel]);
    }
    return n;
}
// Diagnosis (/chosen amethyst-um-diag=1, test images only): what usermanagerd did with the user session. Fresh images keep Data in RAM, so its own
// log is gone after the boot. A thread copies the lines of its two logs (each text at most three times) and its session file into memory, and the
// [um log] and [um kb] rows show them piece by piece, over and over; the number is the offset, for putting the pieces together again.
static constexpr size_t kUmText = 24 * 1024, kUmFile = 6 * 1024, kUmRead = 4096, kUmBuffer = 64 * 1024;
static char *um_text;
static uint8_t *um_file;
static volatile uint32_t um_text_used, um_file_used, um_file_size, um_file_changes;
static volatile int um_log_error = -1, um_file_error = -1;
static int um_read(const char *path, uint64_t at, uint8_t *out, size_t room, size_t *got, uint64_t *size) {
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t vp = nullptr;
    *got = 0;
    int err = vnode_open(path, FREAD | O_NONBLOCK, 0, VNODE_LOOKUP_NOFOLLOW_ANY, &vp, ctx);
    if (err) return err;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    err = vnode_vtype(vp) == VREG ? vnode_getattr(vp, &va, ctx) : EINVAL;
    if (!err) {
        *size = va.va_data_size;
        if (at < *size) {
            const size_t want = *size - at < room ? size_t(*size - at) : room;
            int resid = 0;
            err = vn_rdwr(UIO_READ, vp, reinterpret_cast<char *>(out), int(want), off_t(at), UIO_SYSSPACE, 0, vfs_context_ucred(ctx), &resid,
                          vfs_context_proc(ctx));
            if (!err) *got = want - size_t(resid);
        }
    }
    const int closed = vnode_close(vp, FREAD, ctx);
    return err ? err : closed;
}
// Digits are left out of the comparison: they are the time and the process.
static bool um_line_wanted(const uint8_t *line, size_t n) {
    static uint32_t seen[256];
    static uint8_t times[256];
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) if (line[i] < '0' || line[i] > '9') h = (h ^ line[i]) * 16777619u;
    if (!h) h = 1;
    for (unsigned i = 0; i < 256; ++i) {
        if (seen[i] == h) return times[i] < 3 && ++times[i];
        if (!seen[i]) {seen[i] = h; times[i] = 1; return true;}
    }
    return false;
}
// The answer to HasSEP that MobileGestalt keeps for all processes: question 420 (0x1a4) in CacheData, a data object of 0x1947 bytes with 8 bytes per
// question, then from 0x1678 one byte each that says whether the answer is there (libMobileGestalt of 24A446).
static volatile int um_has_sep = -1;               // -1 no file, -2 no such data, -3 not answered, else the answer
static void um_mobilegestalt(uint8_t *buffer, size_t room) {
    size_t got = 0;
    uint64_t size = 0;
    if (um_read("/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist", 0,
                buffer, room, &got, &size)) {um_has_sep = -1; return;}
    static const uint8_t mark[4] = {0x4f, 0x11, 0x19, 0x47};
    for (size_t i = 0; i + 4 + 0x1947 <= got; ++i) {
        if (memcmp(buffer + i, mark, 4)) continue;
        const uint8_t *data = buffer + i + 4;
        um_has_sep = data[0x1678 + 420] == 1 ? data[420 * 8] : -3;
        return;
    }
    um_has_sep = -2;
}
extern "C" uint32_t amethyst_multiuser_config(void) __attribute__((weak_import));   // BootWatchdogPolicy.c
static void um_thread(void *, wait_result_t) {
    static const char *const logs[2] = {"/private/var/logs/usermanagerd_init.log.0", "/private/var/logs/usermanagerd.log.0"};
    uint64_t at[2] = {0, 0};
    uint8_t *buffer = static_cast<uint8_t *>(IOMallocData(kUmBuffer));
    if (!buffer) {thread_terminate(current_thread()); return;}
    for (;; IOSleep(2000)) {
        if (!aks_data_ready()) continue;
        size_t got = 0;
        uint64_t size = 0;
        for (unsigned f = 0; f < 2; ++f) {
            for (unsigned piece = 0; piece < 16; ++piece) {
                const int err = um_read(logs[f], at[f], buffer, kUmRead, &got, &size);
                if (f) um_log_error = err;
                if (err) break;
                if (size < at[f]) {at[f] = 0; continue;}                      // a new log
                size_t start = 0;
                for (size_t i = 0; i < got; ++i) {
                    if (buffer[i] != '\n' && !(start == 0 && i == kUmRead - 1)) continue;
                    const size_t n = i - start;
                    const uint32_t used = um_text_used;
                    if (n && used + n + 2 <= kUmText && um_line_wanted(buffer + start, n)) {
                        memcpy(um_text + used, buffer + start, n);
                        um_text[used + n] = '|';
                        __atomic_store_n(&um_text_used, uint32_t(used + n + 1), __ATOMIC_RELEASE);
                    }
                    start = i + 1;
                }
                at[f] += start;
                if (!start) break;                                            // no whole line yet
            }
        }
        um_mobilegestalt(buffer, kUmBuffer);
        const int err = um_read("/private/var/keybags/usersession.kb", 0, buffer, kUmFile, &got, &size);
        um_file_error = err;
        if (!err && (got != um_file_used || memcmp(buffer, um_file, got))) {
            memcpy(um_file, buffer, got);
            um_file_size = uint32_t(size);
            um_file_changes = um_file_changes + 1;
            __atomic_store_n(&um_file_used, uint32_t(got), __ATOMIC_RELEASE);
        }
    }
}
static void um_start(void) {
    if (um_text || !aks_switch("amethyst-um-diag")) return;
    um_text = static_cast<char *>(IOMallocData(kUmText));
    um_file = static_cast<uint8_t *>(IOMallocData(kUmFile));
    thread_t thread = THREAD_NULL;
    if (um_text && um_file && kernel_thread_start(um_thread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
// Rows of BootLog.c, called from its one writer thread.
int amethyst_um_row(unsigned index, char *row, size_t size) {
    static uint32_t text_at, file_at;
    if (!um_text || !um_file || size < 400) return 0;
    if (!index) return snprintf(row, size, "[um] log=%d text=%u file=%d size=%u changes=%u user=%x hassep=%d", um_log_error, um_text_used, um_file_error,
                                um_file_size, um_file_changes, amethyst_multiuser_config ? amethyst_multiuser_config() : ~0u, um_has_sep);
    if (index <= 4) {
        const uint32_t used = __atomic_load_n(&um_text_used, __ATOMIC_ACQUIRE);
        if (text_at >= used) {text_at = 0; if (index > 1) return 0;}
        if (!used) return 0;
        const uint32_t n = used - text_at < 360 ? used - text_at : 360;
        const int head = snprintf(row, size, "[um log %05u] ", text_at);
        memcpy(row + head, um_text + text_at, n);
        // The row's end loses its spaces (put() in BootLog.c).
        row[head + n] = '~';
        row[head + n + 1] = 0;
        text_at += n;
        return head + int(n) + 1;
    }
    if (index <= 6) {
        const uint32_t used = __atomic_load_n(&um_file_used, __ATOMIC_ACQUIRE);
        if (file_at >= used) {file_at = 0; if (index > 5) return 0;}
        if (!used) return 0;
        const uint32_t n = used - file_at < 180 ? used - file_at : 180;
        int at = snprintf(row, size, "[um kb %u:%05u] ", um_file_changes, file_at);
        for (uint32_t i = 0; i < n; ++i) at += snprintf(row + at, size - size_t(at), "%02x", um_file[file_at + i]);
        file_at += n;
        return at;
    }
    return 0;
}
// The number pad (/chosen amethyst-sep-node=1): profiled keeps the keyboard type of a passcode only when MobileGestalt says HasSEP, which is
// "IODeviceTree:/arm-io/sep has a name". A bare entry, no nub: no driver matches on it. Not in the device tree file, and not before the boot tasks
// are through: init_data_protection (seputil) would wait for a real Secure Enclave and end the boot (kaud157). If they never are, no node.
extern "C" uint32_t amethyst_boot_tasks_done __attribute__((weak_import));   // kern_exit.c (native-d94-exit-ring.patch)
static void sep_node_thread(void *, wait_result_t) {
    for (unsigned i = 0; i < 30000 && __atomic_load_n(&amethyst_boot_tasks_done, __ATOMIC_ACQUIRE) != 3; ++i) IOSleep(10);
    int result = -1;
    if (__atomic_load_n(&amethyst_boot_tasks_done, __ATOMIC_ACQUIRE) == 3) {
        result = -2;
        IORegistryEntry *parent = IORegistryEntry::fromPath("/arm-io", gIODTPlane), *node = new IORegistryEntry;
        OSData *name = OSData::withBytes("sep", 4);
        if (parent && node && name && node->init() && node->setProperty("name", name)) {
            node->setName("sep", gIODTPlane);
            if (node->attachToParent(parent, gIODTPlane)) result = 2;
        }
        OSSafeReleaseNULL(name);
        OSSafeReleaseNULL(node);                   // the plane keeps its own reference
        OSSafeReleaseNULL(parent);
    }
    uint64_t now = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &now);
    sep_node_ms = uint32_t(now / 1000000);
    sep_node = result;
    thread_terminate(current_thread());
}
static void sep_node_start(void) {
    if (sep_node || !&amethyst_boot_tasks_done || !aks_switch("amethyst-sep-node")) return;
    thread_t thread = THREAD_NULL;
    sep_node = 1;
    if (kernel_thread_start(sep_node_thread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else sep_node = -3;
}
// The component asks through these and falls back to the platform's default at -1 (iOS: no per-user bags, no soft lock). The passcode
// mode is above.
int native_aks_per_user_not_found(void) { return -1; }
int native_aks_soft_screen_lock(void) { return -1; }
void native_aks_call_detail(uint32_t, uint32_t, uint64_t, int32_t) {}
static void native_keyevents_probe(void) {
    unsigned enabled = 0, original = 0;
    if (!PE_parse_boot_argn("offline-key-events", &enabled, sizeof(enabled)) || enabled != 1 ||
        native_keyevents_stage) return;
    native_keyevents_stage = 1;
    PE_parse_boot_argn("offline-keystore", &original, sizeof(original));
    native_keyevents_status = kIOReturnNotPermitted;
    // An explicit plane requires a path without a second plane prefix.
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) { native_keyevents_status = kIOReturnNoDevice; return; }
    OSData *data = chosen ? OSDynamicCast(OSData, chosen->getProperty("ephemeral-storage")) : nullptr;
    uint32_t ephemeral = 0;
    if (data && data->getLength() == sizeof(ephemeral))
        memcpy(&ephemeral, data->getBytesNoCopy(), sizeof(ephemeral));
    OSSafeReleaseNULL(chosen);
    // A persistent Data store (no ephemeral-storage) still has no SEP: sheng-aks keeps the owned service for it.
    if ((ephemeral != 1 && !native_aks_state_enabled()) || original) return;
    const OSSymbol *name = OSSymbol::withCString("AppleKeyStore");
    bool absent = name && !OSMetaClass::getMetaClassWithName(name);
    OSSafeReleaseNULL(name);
    if (!absent) return;
    IOService *provider = IOService::getResourceService();
    if (!provider) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return;
    native_keyevents_static_init();
    native_keyevents_status = OSMetaClass::postModLoad(handle);
    if (native_keyevents_status) return;
    // Both locks independently: the keybag lock comes first (a client can arrive before any slot write), and a failed
    // write lock must not leave a keybag lock; a failed keybag lock must not leave a write lock that then hangs in the thread.
    if (native_aks_keybag_enabled() > 0) {
        if (!aks_keybag_lock_ptr) aks_keybag_lock_ptr = IOLockAlloc();
        if (aks_keybag_lock_ptr && !aks_write_lock) aks_write_lock = IOLockAlloc();
        if (!aks_write_lock) { IOLockFree(aks_keybag_lock_ptr); aks_keybag_lock_ptr = nullptr; }
    }
    um_start();
    sep_node_start();
    native_keyevents_stage = 2;
    IOService *service = native_keyevents_allocate();
    bool initialized = service && service->init();
    bool attached = initialized && service->attach(provider);
    bool started = attached && service->start(provider);
    if (!started) {
        if (attached) service->detach(provider);
        OSSafeReleaseNULL(service);
        native_keyevents_status = kIOReturnError;
        return;
    }
    native_keyevents_service = (uintptr_t)service;
    native_keyevents_status = kIOReturnSuccess;
    native_keyevents_stage = 3;
}
volatile uint32_t native_keystore_stage;
volatile int native_keystore_load_status = -1;
volatile uint64_t native_keystore_service;
volatile uint32_t native_keystore_class_size;
__attribute__((noinline)) void native_keystore_checkpoint(void) {
    __asm__ volatile("" ::: "memory");
}
void native_keystore_probe(void) {
    native_keyevents_probe();
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("offline-keystore", &enabled, sizeof(enabled)) || enabled != 1 ||
        native_keystore_stage) return;
    native_keystore_stage = 1;
    native_keystore_load_status = OSKext::loadKextWithIdentifier(
        "com.apple.driver.AppleSEPKeyStore", true, false,
        kOSKextExcludeNone, kOSKextExcludeNone, nullptr);
    native_keystore_stage = 2;
    if (!native_keystore_load_status) {
        OSDictionary *matching = IOService::serviceMatching("AppleKeyStore");
        IOService *service = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
        native_keystore_service = (uintptr_t)service;
        if (service) native_keystore_class_size = service->getMetaClass()->getClassSize();
        OSSafeReleaseNULL(service);
        OSSafeReleaseNULL(matching);
    }
    native_keystore_stage = 3;
    native_keystore_checkpoint();
}
}
