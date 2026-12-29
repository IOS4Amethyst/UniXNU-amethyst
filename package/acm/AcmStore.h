/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The contexts of the credential manager stand-in (AppleCredentialManager, "ACM"): pure C, tested on the host (scripts/test-acm.py).
 * Derived from TongHuaQWQ/MinimalAppleACM 4869843; the command formats were checked against iOS 27.0.1 (24A446).
 * A context is a 16-byte random handle. LocalAuthentication puts a typed passcode into it, encrypted; the keystore reads it there and
 * marks a context as verified. Nothing here decides that a passcode is right, and biometric or watch policies are never satisfied. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* iOS hands the driver's IOReturn to the caller unchanged, so these are the codes ACMLib itself uses. */
enum {ACM_OK = 0, ACM_INVALID = -3, ACM_NO_MEMORY = -4, ACM_NOTHING = -7, ACM_OVERFLOW = -16};
#define ACM_UNSUPPORTED ((int32_t)0xe00002c7)       /* kIOReturnUnsupported */
#define ACM_DENIED      ((int32_t)0xe00002e2)       /* kIOReturnNotPermitted */
enum {ACM_HANDLE = 16, ACM_CONTEXTS = 128, ACM_SLOTS = 8, ACM_SLOT_BYTES = 256, ACM_ENV = 16, ACM_ENV_BYTES = 128, ACM_POLICY = 48,
      ACM_COMMANDS = 0x40, ACM_MAX_COMMAND = 16384, ACM_VERIFIED_SECONDS = 300, ACM_PASSCODE_MAX = 128, ACM_RATCHET_BYTES = 0x200};

typedef struct {uint32_t type, len; uint8_t encoded, used, bytes[ACM_SLOT_BYTES];} AcmSlot;
typedef struct {
    uint8_t handle[ACM_HANDLE], used, verified;
    uint64_t verifiedAt, touched;       /* seconds; a counter */
    AcmSlot slot[ACM_SLOTS];
} AcmContext;
typedef struct {uint32_t id, len; uint8_t used, bytes[ACM_ENV_BYTES];} AcmEnv;
typedef struct {
    bool (*random)(void *dst, size_t len);
    uint64_t clock;
    AcmContext context[ACM_CONTEXTS];
    AcmEnv env[ACM_ENV];
    /* For the log: numbers and policy names only, never handles or contents. */
    uint32_t total, evicted, resolved, unresolved, marked, satisfied, unsatisfied, count[ACM_COMMANDS], failed[ACM_COMMANDS];
    int32_t rc[ACM_COMMANDS];           /* the last failure */
    uint32_t lastType;                  /* credential or data type of the last refused or unknown request */
    uint32_t lastData;                  /* the last refused read: data type | property << 16 */
    uint32_t plainLen, plainDigits, plainNul;   /* the last passcode read as text: its length, digits only, a zero byte in it */
    char policy[ACM_POLICY];            /* the last one asked for */
} AcmStore;

void acm_store_init(AcmStore *s, bool (*random)(void *, size_t));
/* One command (selector 0). *outSize: room in, bytes written out (0 after an error). now: seconds since boot. */
int32_t acm_store_command(AcmStore *s, uint64_t now, const uint8_t *in, size_t inSize, uint8_t *out, size_t *outSize);
/* For the keystore: the passcode a context holds. ACM_OK with *len 0: the context exists and holds none (an empty passcode).
 * ACM_INVALID: no such context, or what it holds cannot be read; the caller must refuse then. */
int32_t acm_store_passcode(AcmStore *s, const uint8_t handle[ACM_HANDLE], uint8_t *out, size_t cap, size_t *len);
/* The keystore checked a passcode for this context. */
int32_t acm_store_mark_verified(AcmStore *s, uint64_t now, const uint8_t handle[ACM_HANDLE]);
uint32_t acm_store_contexts(const AcmStore *s);
int acm_store_row(const AcmStore *s, char *row, size_t size);
#ifdef __cplusplus
}
#endif
