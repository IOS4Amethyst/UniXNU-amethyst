#!/usr/bin/env python3
"""A passcode's life through credential manager handles, as iOS 27.0.1 does it: the real keystore with the real store (package/acm).

usage: test-keystore-acm.py COMPONENT_DIR    (drivers/AppleKeyStoreState with patches/keystore applied; CXX=clang++, CC=clang)
The lockout this guards against: selector 15 storing the bytes of a handle as the new passcode."""
import os, re, subprocess, sys, tempfile
from pathlib import Path
core, acm = Path(sys.argv[1]).resolve(), Path(__file__).resolve().parent.parent / 'package/acm'
MAIN = r'''
#undef NDEBUG
#include <string>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "IOKit/IOService.h"
#include "IOKit/IOUserClient.h"
#include "NativeKeyStoreEvents.cpp"
#include "AcmStore.h"
extern "C" const uint8_t *test_get_slot(uint32_t idx);
static AcmStore store;
static uint64_t now = 100;
static bool ready = true;
static bool rnd(void *p, size_t n) {for (size_t i = 0; i < n; ++i) static_cast<uint8_t *>(p)[i] = (uint8_t)rand(); return true;}
static std::string events;                                      // L = lock state changed, F = first unlock
extern "C" void native_aks_state_event(uint32_t m) {assert(m == 0xe3ffd00d || m == 0xe3ffd00f); events += m == 0xe3ffd00d ? 'L' : 'F';}
static bool told(const char *want) {const bool ok = events == want; if (!ok) fprintf(stderr, "events %s, want %s\n", events.c_str(), want); events.clear(); return ok;}
extern "C" bool native_aks_acm_ready(void) {return ready;}
extern "C" bool native_aks_acm_passcode(const uint8_t h[16], uint8_t *out, size_t cap, size_t *len) {return !acm_store_passcode(&store, h, out, cap, len);}
extern "C" bool native_aks_acm_mark_verified(const uint8_t h[16]) {return !acm_store_mark_verified(&store, now, h);}
struct Ctx {uint8_t h[16];};
static int32_t send(uint8_t op, const void *body, size_t n, uint8_t *out, size_t *room) {
    uint8_t in[600] = {1, 0, 0, 0, op}; memcpy(in + 8, body, n);
    return acm_store_command(&store, now, in, 8 + n, out, room);
}
static Ctx context(const char *code = nullptr) {
    uint8_t out[21]; size_t n = sizeof out; Ctx c;
    assert(!send(0x24, "", 0, out, &n) && n == 21); memcpy(c.h, out, 16);
    if (code) {
        uint8_t b[300] = {}; memcpy(b, c.h, 16); b[16] = 5; b[20] = (uint8_t)strlen(code); memcpy(b + 24, code, strlen(code));
        n = 0; assert(!send(0x28, b, 24 + strlen(code), nullptr, &n));
    }
    return c;
}
static bool satisfied(const Ctx &c) {
    uint8_t b[60] = {}, out[64]; size_t n = sizeof out; memcpy(b, c.h, 16); strcpy((char *)b + 16, "DeviceOwnerAuthentication");
    assert(!send(0x03, b, 48, out, &n)); return out[0];
}
static IOUserClient *client;
static uint32_t call(uint32_t sel, uint64_t *in, uint32_t n, uint64_t *out = nullptr, uint32_t outs = 0) {
    IOExternalMethodArguments a{in, n, out, outs, nullptr, 0};
    return (uint32_t)client->externalMethod(sel, &a);
}
static uint32_t data(uint32_t sel, const void *in, uint32_t n, uint8_t *out, uint32_t *room, uint64_t *scalar = nullptr) {
    IOExternalMethodArguments a;
    a.scalarOutput = scalar; a.scalarOutputCount = scalar ? 1 : 0; a.structureInput = in; a.structureInputSize = n;
    a.structureOutput = out; a.structureOutputSize = room ? *room : 0;
    const uint32_t rc = (uint32_t)client->externalMethod(sel, &a);
    if (room) *room = a.structureOutputSize;
    return rc;
}
// The 16 bytes stored under a name in a DER set of {UTF8String, OCTET STRING}.
static const uint8_t *entry(const uint8_t *der, uint32_t n, const char *name) {
    const uint8_t k = (uint8_t)strlen(name);
    for (uint32_t i = 0; i + 6 + k + 16 <= n; ++i)
        if (der[i] == 0x30 && der[i + 1] == k + 20 && der[i + 2] == 0x0c && der[i + 3] == k && !memcmp(der + i + 4, name, k) && der[i + 4 + k] == 4 && der[i + 5 + k] == 16)
            return der + i + 6 + k;
    return nullptr;
}
static uint32_t passcodes() {                                     // the configuration's count of passcode changes
    uint8_t conf[256]; uint32_t n = sizeof conf; assert(!data(31, nullptr, 0, conf, &n));
    for (uint32_t i = 0; i + 8 <= n; ++i) if (!memcmp(conf + i, "\x0c\x03" "cpg\x02\x01", 7)) return conf[i + 7];
    abort();
}
static uint64_t P(const void *p) {return reinterpret_cast<uintptr_t>(p);}
// The arguments keybagd uses: kChangeSecretAcm in input 11, no key encryption key.
static uint32_t change(const void *o, uint64_t on, const void *p, uint64_t n, uint64_t flags = 4) {
    uint64_t in[12] = {0, 0, 0, P(o), on, P(p), n, 0, 0, 0, 0, flags}, out[1] = {99};
    const uint32_t rc = call(15, in, 12, out, 1); assert(rc || out[0] == 0); return rc;
}
static uint32_t change(const Ctx &o, const Ctx &n) {return change(o.h, 16, n.h, 16);}
static size_t pack(uint8_t *b, const void *a, uint32_t an, const void *c, uint32_t cn) {
    memset(b, 0, 528); b[0] = 2; memcpy(b + 4, &an, 4); if (an) memcpy(b + 8, a, an);
    size_t at = 8 + ((an + 3) & ~3u); memcpy(b + at, &cn, 4); if (cn) memcpy(b + at + 4, c, cn); return at + 4 + ((cn + 3) & ~3u);
}
static uint32_t verify(const void *a, uint32_t an, uint64_t isHandle, const Ctx *mark, uint64_t memento = 0) {
    uint8_t b[528]; const size_t n = pack(b, a, an, mark ? mark->h : nullptr, mark ? 16 : 0);
    uint64_t in[5] = {0, memento, P(b), n, isHandle}; return call(42, in, 5);
}
static uint32_t verify(const Ctx &c, const Ctx *mark = nullptr) {return verify(c.h, 16, 1, mark);}
static uint32_t unlock(const void *p, uint64_t n, uint64_t isHandle) {uint64_t in[4] = {0, P(p), n, isHandle}; return call(9, in, 4);}
static uint32_t lockState() {uint64_t in[1] = {0}, out[1] = {}; assert(!call(7, in, 1, out, 1)); return (uint32_t)out[0];}
static void state(bool has, bool isLocked, uint32_t fails) {
    bool h, l; uint32_t f, b; native_aks_query_keybag_state(&h, &l, &f, &b);
    if (h != has || (has && (l != isLocked || f != fails))) {fprintf(stderr, "state %d %d %u, want %d %d %u\n", h, l, f, has, isLocked, fails); abort();}
}
static void lock() {uint64_t in[1] = {0}; assert(!call(8, in, 1));}
int main() {
    acm_store_init(&store, rnd);
    auto *dev = static_cast<AppleKeyStore *>(native_keyevents_allocate());
    assert(dev->start(nullptr) && !dev->newUserClient(nullptr, nullptr, 0, nullptr, &client));
    assert(!native_aks_keybag_load_slots(test_get_slot(0), test_get_slot(1)));
    const uint32_t WRONG = 0xe00002ce, NONE = 0xe00002f0, BAD = (uint32_t)kIOReturnBadArgument, UNSUP = 0xe00002c7, LOCKED = 0xe00002e2;
    const Ctx unknown = {{1, 2, 3}};
    const uint8_t twice[32] = {};
    assert(lockState() >> 22 & 1);                              // keybagd's one-step change
    // No passcode yet: the empty one is right and satisfies the context it was checked for; nothing else is.
    Ctx empty = context(), mark = context();
    assert(!satisfied(mark) && !verify(empty, &mark) && satisfied(mark) && !satisfied(empty));
    Ctx other = context(), typed = context("1234");
    assert(verify(typed, &other) == NONE && verify(unknown, &other) == BAD && verify("1234", 4, 0, &other) == NONE && !satisfied(other));
    // Handles that lead nowhere, damaged sizes, no manager: refused, and still no passcode.
    assert(change(empty, unknown) == BAD && change(unknown, typed) == BAD && change(empty.h, 16, typed.h, 15) == BAD && change(empty.h, 16, twice, 32) == BAD);
    ready = false; assert(change(empty, typed) == UNSUP && !(lockState() >> 22 & 1)); ready = true;
    state(false, false, 0);
    assert(told(""));                                             // nothing changed so far
    // Set it: from an empty context, then the plain digits are the passcode and the handle's bytes are not.
    assert(passcodes() == 0 && !change(empty, typed) && passcodes() == 1); state(true, false, 0); assert(told("L"));
    lock(); state(true, true, 0); assert(told("L")); lock(); lockState(); assert(told(""));
    assert(unlock(typed.h, 16, 0) == WRONG); state(true, true, 1); assert(told(""));
    assert(!unlock("1234", 4, 0)); state(true, false, 0); assert(told("L"));
    // Unlock by handle; an unknown or an empty one is no guess.
    lock();
    assert(unlock(unknown.h, 16, 1) == BAD && unlock(typed.h, 8, 1) == BAD && unlock(context().h, 16, 1) == LOCKED); state(true, true, 0);
    assert(unlock(context("9999").h, 16, 1) == WRONG); state(true, true, 1);
    assert(!unlock(typed.h, 16, 1)); state(true, false, 0);
    // Verify: marks the second context only when right; wrong codes count once; the memento question and an empty code are no guesses.
    assert(!satisfied(other) && verify(context("1235"), &other) == WRONG && !satisfied(other)); state(true, false, 1);
    assert(verify(typed.h, 16, 1, &other, 1) == NONE && verify(empty, &other) == WRONG && verify(unknown, &other) == BAD && !satisfied(other)); state(true, false, 1);
    assert(!verify(typed, &other) && satisfied(other)); state(true, false, 0);
    assert(!verify("1234", 4, 0, &(mark = context())) && satisfied(mark) && verify("4321", 4, 0, &(mark = context())) == WRONG && !satisfied(mark));
    assert(!verify("1234\0\0", 6, 0, nullptr) && !verify(typed)); state(true, false, 0);
    // Change it: the old code must be right.
    Ctx next = context("567890");
    assert(change(context("0000"), next) == WRONG && change(empty, next) == WRONG && change(unknown, next) == BAD && change(typed, unknown) == BAD);
    assert(!verify("1234", 4, 0, nullptr));
    assert(passcodes() == 1 && !change(typed, next) && passcodes() == 2 && verify(typed) == WRONG && !verify(next) && !verify("567890", 6, 0, nullptr));
    // With the plain codes, as older callers do; a code of NULs is no request to remove the passcode.
    assert(change("567890", 6, "\0\0", 2, 0) == BAD && !verify(next) && !change("567890", 6, "1111\0", 5, 0) && !verify(context("1111")));
    // Restart with a passcode: known once the bag is read, and the first unlock is announced as such, once.
    events.clear();
    { std::string s0((const char *)test_get_slot(0), 4096), s1((const char *)test_get_slot(1), 4096);
      assert(!native_aks_keybag_load_slots((const uint8_t *)s0.data(), (const uint8_t *)s1.data())); }
    assert(events.empty() && !(lockState() & 4) && told("L") && passcodes() == 3);
    assert(!unlock("1111", 4, 0) && told("FL")); lock(); assert(!unlock("1111", 4, 0) && told("LL"));
    // Remove it.
    assert(change(next, empty) == WRONG && change(context("1111"), empty) == 0 && passcodes() == 4); state(false, false, 0); assert(told("L"));
    assert(!verify(empty, &(mark = context())) && satisfied(mark));
    // keybagd asks who the primary user is and compares with the configuration; anything missing or different fails the change.
    uint8_t who[256], conf[256]; uint32_t whoN = sizeof who, confN = sizeof conf, small = 40;
    assert(!data(125, nullptr, 0, who, &whoN) && !data(31, nullptr, 0, conf, &confN));
    assert(who[0] == 0x31 && who[1] == whoN - 2);
    const uint8_t *user = entry(who, whoN, "uuid"), *group = entry(who, whoN, "guid"), *kid = entry(who, whoN, "kid");
    assert(user && group && kid && memcmp(user, group, 16) && memcmp(user, kid, 16));
    const uint8_t *cu = entry(conf, confN, "uuuid"), *cg = entry(conf, confN, "guuid");
    assert(cu && cg && !memcmp(user, cu, 16) && !memcmp(group, cg, 16));
    assert(data(125, nullptr, 0, who, &small));
    // It then saves a four byte marker instead of the bag and wants it to load as the system bag.
    uint64_t bag = 99; assert(!data(6, "0dnh", 4, nullptr, nullptr, &bag) && bag == 0);
    assert(data(6, "0dnx", 4, nullptr, nullptr, &(bag = 99)) == LOCKED && data(6, "hnd0", 4, nullptr, nullptr, &(bag = 99)) == LOCKED);
    assert(data(6, "0dnh", 3, nullptr, nullptr, &(bag = 99)) == LOCKED && data(6, "0dnh0", 5, nullptr, nullptr, &(bag = 99)) == LOCKED);
    // Epilogue with the handle flag, as keybagd sends it.
    uint64_t in[4] = {0, P(empty.h), 16, 1}; assert(!call(105, in, 4));
    puts("PASS");
}
'''
with tempfile.TemporaryDirectory() as d:
    work = Path(d)
    source = (core / 'test_keybag_crypto.py').read_text()
    scope = {'__file__': str(core / 'test_keybag_crypto.py'), '__name__': 'double'}
    exec(compile(source, 'test_keybag_crypto.py', 'exec'), scope)
    scope['write_iokit_stubs'](work)
    callbacks = re.search(r'''"callbacks_integration\.cpp"\)\.write_text\(r\'\'\'(.*?)\'\'\'''', source, re.S).group(1)
    (work / 'callbacks.cpp').write_text(callbacks)
    (work / 'main.cpp').write_text(MAIN)
    san = ['-g', '-O1', '-w', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', work, '-I', core, '-I', acm]
    subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-DACM_HOST_TEST', *san, '-c', acm / 'AcmStore.c', '-o', work / 'store.o'], check=True)
    subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Dweak_import=weak', '-DNATIVE_AKS_HOST_TEST=1', '-DXNU_TARGET_OS_OSX=0', *san,
                    work / 'main.cpp', work / 'callbacks.cpp', work / 'store.o', '-o', work / 'test'], check=True)
    sys.exit(subprocess.run([work / 'test'], env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'}, timeout=100).returncode)
