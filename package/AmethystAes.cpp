// SPDX-License-Identifier: BSD-2-Clause-Patent
// Starts the software AES accelerator (drivers/SoftwareAES, NativeAES: software keys only) once. The original AppleImage4 waits without a
// timeout for an IOAESAccelerator; with none IOKit never goes quiet, and configd then waits 240 s before it sets up the Wi-Fi interface.
// CONFIG_XNU_NATIVE_AES cannot be used here: it wants the prelinked crypto bootstrap. amethyst-aes=0 leaves it out.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
extern kmod_info_t g_kernel_kmod_info;
extern "C" {
void native_aes_static_init(void) __asm__("__GLOBAL__sub_I_NativeAES.cpp");
OSReturn OSKextRegisterBoardClasses(const char *, void (*)(void)) __attribute__((weak_import));
kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern volatile uint32_t native_aes_kat_status;
// 0 not tried, 1 running, 2 switched off; negative: the step that failed (-1 family, -2 class, -3 registration, -4 allocation, -5 start)
int amethyst_aes_state;
void amethyst_aes_start(void) {
    static bool tried = false;
    if (__atomic_exchange_n(&tried, true, __ATOMIC_ACQ_REL)) return;
    unsigned enabled = 1;
    PE_parse_boot_argn("amethyst-aes", &enabled, sizeof enabled);
    if (enabled != 1) {amethyst_aes_state = 2; return;}
    if (!OSKextRegisterBoardClasses || OSKextLoadKextWithIdentifier("com.apple.iokit.IOCryptoAcceleratorFamily")) {amethyst_aes_state = -1; return;}
    const OSSymbol *name = OSSymbol::withCString("IOAESAccelerator");
    const OSMetaClass *meta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    if (name) name->release();
    if (!meta || meta->getClassSize() != 0x120) {amethyst_aes_state = -2; return;}
    if (OSKextRegisterBoardClasses(g_kernel_kmod_info.name, native_aes_static_init)) {amethyst_aes_state = -3; return;}
    OSObject *object = OSMetaClass::allocClassWithName("NativeAES");
    IOService *aes = OSDynamicCast(IOService, object), *provider = IOService::getResourceService();
    if (!aes || !provider || !aes->init()) {if (object) object->release(); amethyst_aes_state = -4; return;}
    if (!aes->attach(provider)) {aes->release(); amethyst_aes_state = -4; return;}
    if (!aes->start(provider)) {aes->detach(provider); aes->release(); amethyst_aes_state = -5; return;}
    amethyst_aes_state = 1;   // lives until reboot
}
}
