// SPDX-License-Identifier: BSD-2-Clause-Patent
// Starts the credential manager stand-in once, with /chosen u32 amethyst-acm=1, and links it to the keystore (NativeKeyStoreEvents.cpp),
// which reads typed passcodes out of its contexts and marks the ones it checked. Without the switch iOS finds no such service, as before.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <mach/kmod.h>
#include <sys/random.h>
#include "AmethystAcm.h"
extern kmod_info_t g_kernel_kmod_info;
extern "C" {
void amethyst_acm_static_init(void) __asm__("__GLOBAL__sub_I_AmethystAcm.cpp");
OSReturn OSKextRegisterBoardClasses(const char *, void (*)(void)) __attribute__((weak_import));
bool amethyst_chosen_u32(const char *name, uint32_t *value) __attribute__((weak_import));       // AmethystChosen.cpp
static IOLock *acm_lock;
static AcmStore *acm_store;
static volatile int acm_state;      // 0 not tried, 1 running, 2 switched off; negative: -1 memory, -2 class registration, -3 start
static bool acm_random(void *dst, size_t len) {read_random(dst, (u_int)len); return true;}
static uint64_t acm_seconds(void) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000000;
}
int32_t amethyst_acm_command(const void *in, size_t inSize, void *out, size_t *outSize) {
    IOLockLock(acm_lock);
    const int32_t rc = acm_store_command(acm_store, acm_seconds(), static_cast<const uint8_t *>(in), inSize, static_cast<uint8_t *>(out), outSize);
    IOLockUnlock(acm_lock);
    return rc;
}
// The keystore's side.
bool native_aks_acm_ready(void) {return __atomic_load_n(&acm_state, __ATOMIC_ACQUIRE) == 1;}
bool native_aks_acm_passcode(const uint8_t handle[16], uint8_t *out, size_t cap, size_t *len) {
    *len = 0;
    if (!native_aks_acm_ready()) return false;
    IOLockLock(acm_lock);
    const int32_t rc = acm_store_passcode(acm_store, handle, out, cap, len);
    IOLockUnlock(acm_lock);
    return rc == ACM_OK;
}
bool native_aks_acm_mark_verified(const uint8_t handle[16]) {
    if (!native_aks_acm_ready()) return false;
    IOLockLock(acm_lock);
    const int32_t rc = acm_store_mark_verified(acm_store, acm_seconds(), handle);
    IOLockUnlock(acm_lock);
    return rc == ACM_OK;
}
int amethyst_acm_row(char *row, size_t size) {      // BootLog.c
    if (!acm_state || acm_state == 2) return 0;
    if (acm_state < 0) return snprintf(row, size, "[acm] st=%d", acm_state);
    IOLockLock(acm_lock);
    const int n = acm_store_row(acm_store, row, size);
    IOLockUnlock(acm_lock);
    return n;
}
void amethyst_acm_start(void) {
    static bool tried = false;
    if (__atomic_exchange_n(&tried, true, __ATOMIC_ACQ_REL)) return;
    uint32_t enabled = 0;
    if (!amethyst_chosen_u32 || !amethyst_chosen_u32("amethyst-acm", &enabled) || enabled != 1) {acm_state = 2; return;}
    acm_lock = IOLockAlloc();
    acm_store = static_cast<AcmStore *>(IOMalloc(sizeof(AcmStore)));
    if (!acm_lock || !acm_store) {acm_state = -1; return;}
    acm_store_init(acm_store, acm_random);
    if (!OSKextRegisterBoardClasses || OSKextRegisterBoardClasses(g_kernel_kmod_info.name, amethyst_acm_static_init)) {acm_state = -2; return;}
    IOService *service = amethyst_acm_allocate(), *provider = IOService::getResourceService();
    if (!service || !provider || !service->init() || !service->attach(provider)) {if (service) service->release(); acm_state = -3; return;}
    __atomic_store_n(&acm_state, 1, __ATOMIC_RELEASE);      // start() publishes the service: clients may come at once
    if (!service->start(provider)) {
        __atomic_store_n(&acm_state, -3, __ATOMIC_RELEASE);
        service->detach(provider);
        service->release();
    }                                                       // else it lives until reboot
}
}
