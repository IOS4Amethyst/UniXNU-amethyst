/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See AcmStore.h. Differences from MinimalAppleACM: random handles and seeds, iOS's error codes and data types (5: a passcode that cannot be
 * read back, 7: one that can), an empty passcode, the ratchet question, no passcode kept after a check, no request bytes in the log. */
#include "AcmStore.h"
#include "AcmCrypto.h"
#ifdef ACM_HOST_TEST
#include <stdio.h>
#else
extern int snprintf(char *, size_t, const char *, ...) __attribute__((format(printf, 3, 4)));
#endif

enum {DATA_PLAIN = 1, DATA_SECURE = 5, DATA_READABLE = 7, DATA_SEED = 13, DATA_SEED2 = 14};
enum {PARAM_ENCODING = 0x0e, ENCODING_V2 = 2, SEED_BYTES = 32, V2_EXTRA = 33, ENV_POOL = 0x45, POOL_BYTES = 26};
enum {REQ_PASSCODE_VALIDATED = 1, REQ_SATISFIED = 2, CRED_PASSCODE = 1, CRED_PASSPHRASE = 2};

static uint32_t get32(const uint8_t *p) {return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put32(uint8_t *p, uint32_t v) {for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));}
static bool is_passcode(uint32_t type) {return type == DATA_PLAIN || type == DATA_SECURE || type == DATA_READABLE;}

void acm_store_init(AcmStore *s, bool (*random)(void *, size_t)) {
    memset(s, 0, sizeof *s);
    s->random = random;
}

static AcmContext *find(AcmStore *s, const uint8_t *handle) {
    for (unsigned i = 0; i < ACM_CONTEXTS; ++i)
        if (s->context[i].used && acm_ct_memeq(s->context[i].handle, handle, ACM_HANDLE)) {
            s->context[i].touched = ++s->clock;
            return &s->context[i];
        }
    return NULL;
}
static AcmSlot *slot_of(AcmContext *c, uint32_t type) {
    for (unsigned i = 0; i < ACM_SLOTS; ++i) if (c->slot[i].used && c->slot[i].type == type) return &c->slot[i];
    return NULL;
}
static int32_t slot_set(AcmContext *c, uint32_t type, const uint8_t *bytes, uint32_t len, bool encoded) {
    AcmSlot *slot = slot_of(c, type);
    if (slot) acm_secure_zero(slot, sizeof *slot);
    if (!len) return ACM_OK;
    if (len > ACM_SLOT_BYTES) return ACM_OVERFLOW;
    for (unsigned i = 0; !slot && i < ACM_SLOTS; ++i) if (!c->slot[i].used) slot = &c->slot[i];
    if (!slot) return ACM_NO_MEMORY;
    slot->used = 1;
    slot->type = type;
    slot->len = len;
    slot->encoded = encoded;
    memcpy(slot->bytes, bytes, len);
    return ACM_OK;
}

/* A client that dies leaves its contexts behind: when the table is full the one used longest ago goes, verified ones last. */
static AcmContext *create(AcmStore *s) {
    AcmContext *c = NULL;
    uint8_t handle[ACM_HANDLE];
    if (!s->random || !s->random(handle, sizeof handle)) return NULL;
    for (unsigned i = 0; i < ACM_CONTEXTS; ++i) {
        AcmContext *x = &s->context[i];
        if (!x->used) {c = x; break;}
        if (!c || x->verified < c->verified || (x->verified == c->verified && x->touched < c->touched)) c = x;
    }
    if (c->used) ++s->evicted;
    acm_secure_zero(c, sizeof *c);
    memcpy(c->handle, handle, sizeof handle);
    c->used = 1;
    c->touched = ++s->clock;
    return c;
}
static bool verified(AcmContext *c, uint64_t now) {
    if (c->verified && (now < c->verifiedAt || now - c->verifiedAt > ACM_VERIFIED_SECONDS)) c->verified = 0;
    return c->verified;
}

static bool contains(const char *text, size_t len, const char *word) {       /* word in lower case */
    const size_t n = strlen(word);
    for (size_t i = 0; i + n <= len; ++i) {
        size_t j = 0;
        while (j < n && (text[i + j] >= 'A' && text[i + j] <= 'Z' ? text[i + j] + 32 : text[i + j]) == word[j]) ++j;
        if (j == n) return true;
    }
    return false;
}
/* Policies that ask for something else than the passcode stay unsatisfied, whatever was checked. */
static bool passcode_is_enough(const char *policy, size_t len) {
    static const char *const other[] = {"bio", "touchid", "faceid", "watch", "companion", "humanpresence", "doublepress"};
    /* Stolen Device Protection's policy, asked whenever the passcode is changed or turned off. It wants a face and an hour's wait only while that
     * protection is on. Here it cannot be: turning it on needs an enrolled face, and its clock (control request 0x1a) is refused. */
    static const char ratchet[] = "BiometricRatchetAuthentication";
    if (!len) return false;
    if (len == sizeof ratchet - 1 && !memcmp(policy, ratchet, len)) return true;
    for (unsigned i = 0; i < sizeof other / sizeof *other; ++i) if (contains(policy, len, other[i])) return false;
    return true;
}
static int32_t verify_policy(AcmStore *s, AcmContext *c, uint64_t now, const uint8_t *in, size_t inSize, uint8_t *out, size_t *outSize, size_t room) {
    const char *policy = (const char *)in + 24;
    size_t len = 0;
    while (24 + len < inSize && len < 128 && policy[len]) ++len;
    size_t n = 0;
    for (; n < len && n < ACM_POLICY - 1; ++n) s->policy[n] = policy[n] > ' ' && policy[n] < 127 ? policy[n] : '?';
    s->policy[n] = 0;
    /* u32 satisfied, then one requirement: type, state, flags, data length, data (ACMLib wants the 4 bytes of this type) */
    if (room < 24) return ACM_INVALID;
    const bool ok = verified(c, now) && passcode_is_enough(policy, len);
    if (ok) ++s->satisfied; else ++s->unsatisfied;
    memset(out, 0, 24);
    put32(out, ok);
    put32(out + 4, REQ_PASSCODE_VALIDATED);
    put32(out + 8, ok ? REQ_SATISFIED : 1);
    put32(out + 16, 4);
    *outSize = 24;
    return ACM_OK;
}

/* The parameters after a data request, u32 count and {u32 id, u32 len, bytes}: how the data is (or shall be) encoded. LocalAuthentication always
 * says it: 2 encrypted, 0 as it is, 0 also with no data at all (Settings' empty old passcode). ManagedConfiguration says nothing: as it is. */
static bool encoding_of(const uint8_t *in, size_t inSize, size_t at, bool *encoded) {
    *encoded = false;
    if (inSize - at < 4) return true;
    uint32_t count = get32(in + at);
    for (at += 4; count; --count) {
        if (inSize - at < 8) return false;
        const uint32_t id = get32(in + at), n = get32(in + at + 4);
        at += 8;
        if (n > inSize - at) return false;
        if (id == PARAM_ENCODING && n) {
            if (in[at] && in[at] != ENCODING_V2) return false;
            *encoded = in[at] == ENCODING_V2;
        }
        at += n;
    }
    return true;
}

/* The other direction of acm_decrypt_transport_v2: [2][iv 16][ciphertext][tag 16], AES-256-GCM. out: len + V2_EXTRA bytes. */
static void encrypt_transport_v2(const uint8_t handle[ACM_HANDLE], const uint8_t seed[SEED_BYTES], const uint8_t iv[16],
                                 const uint8_t *text, size_t len, uint8_t *out) {
    static const uint8_t info[14] = {'a', 'c', 'm', '_', 't', 'r', 'a', 'n', 's', 'p', 'o', 'r', 't', 1};
    uint8_t prk[32], key[32], rk[240], h[16] = {0}, j0[16] = {0}, tag[16] = {0}, block[16] = {0}, ctr[16];
    acm_hmac_sha256(handle, ACM_HANDLE, seed, SEED_BYTES, NULL, 0, prk);
    acm_hmac_sha256(prk, sizeof prk, info, sizeof info, NULL, 0, key);
    acm_aes256_expand_key(key, rk);
    acm_aes256_encrypt_block(rk, block, h);
    acm_gcm_ghash_update(j0, h, iv, 16);
    acm_put_be64(block + 8, 128);
    acm_gcm_ghash_update(j0, h, block, 16);
    out[0] = ENCODING_V2;
    memcpy(out + 1, iv, 16);
    memcpy(ctr, j0, 16);
    for (size_t i = 0; i < len; ++i) {
        if (!(i & 15)) {acm_gcm_inc32(ctr); acm_aes256_encrypt_block(rk, ctr, block);}
        out[17 + i] = (uint8_t)(text[i] ^ block[i & 15]);
    }
    acm_gcm_ghash_update(tag, h, out + 17, len);
    memset(block, 0, 8);
    acm_put_be64(block + 8, (uint64_t)len * 8);
    acm_gcm_ghash_update(tag, h, block, 16);
    acm_aes256_encrypt_block(rk, j0, block);
    for (int i = 0; i < 16; ++i) out[17 + len + (size_t)i] = tag[i] ^ block[i];
    acm_secure_zero(prk, sizeof prk);
    acm_secure_zero(key, sizeof key);
    acm_secure_zero(rk, sizeof rk);
    acm_secure_zero(h, sizeof h);
    acm_secure_zero(block, sizeof block);
}

static int32_t set_data(AcmStore *s, AcmContext *c, const uint8_t *in, size_t inSize) {
    if (inSize < 32) return ACM_INVALID;
    const uint32_t type = get32(in + 24), len = get32(in + 28);
    if (len > inSize - 32) return ACM_INVALID;
    bool encoded = false;
    if (!encoding_of(in, inSize, 32 + (size_t)len, &encoded)) return ACM_INVALID;
    if (type == DATA_SEED || type == DATA_SEED2) return ACM_DENIED;      /* ours to make */
    if (is_passcode(type)) {
        c->verified = 0;
        /* One passcode per context: a new or cleared one leaves no other behind. */
        slot_set(c, DATA_PLAIN, NULL, 0, false);
        slot_set(c, DATA_SECURE, NULL, 0, false);
        slot_set(c, DATA_READABLE, NULL, 0, false);
    }
    const int32_t rc = slot_set(c, type, in + 32, len, encoded);
    if (rc) s->lastType = type;
    return rc;
}

/* The key material LocalAuthentication encrypts with: made at the first request, then the same for the context's life. */
static AcmSlot *seed_of(AcmStore *s, AcmContext *c, uint32_t type) {
    AcmSlot *slot = slot_of(c, type);
    if (slot) return slot;
    uint8_t seed[SEED_BYTES];
    if (!s->random || !s->random(seed, sizeof seed)) return NULL;
    const int32_t rc = slot_set(c, type, seed, sizeof seed, false);
    acm_secure_zero(seed, sizeof seed);
    return rc ? NULL : slot_of(c, type);
}

/* For the log row: iOS picks the lock screen's keyboard from the plain passcode. Only its length and kind are kept, never the code. */
static void note_plain(AcmStore *s, const uint8_t *code, size_t len) {
    s->plainLen = (uint32_t)len;
    s->plainDigits = len != 0;
    s->plainNul = 0;
    for (size_t i = 0; i < len; ++i) {
        if (code[i] < '0' || code[i] > '9') s->plainDigits = 0;
        if (!code[i]) s->plainNul = 1;
    }
}

static int32_t get_data_form(AcmStore *s, AcmContext *c, const uint8_t *in, size_t inSize, uint8_t *out, size_t *outSize, size_t room) {
    if (inSize < 29) return ACM_INVALID;
    const uint32_t type = get32(in + 24) & 0xffff, property = get32(in + 24) >> 16;
    if (property) return ACM_NOTHING;
    if (type == DATA_SECURE) return ACM_DENIED;
    bool encoded;
    if (!encoding_of(in, inSize, 29, &encoded)) return ACM_INVALID;
    AcmSlot *slot = type == DATA_SEED || type == DATA_SEED2 ? seed_of(s, c, type) : slot_of(c, type);
    if (!slot) return type == DATA_SEED || type == DATA_SEED2 ? ACM_NO_MEMORY : ACM_NOTHING;
    /* The reader says which form it wants, whoever put the passcode in: LocalAuthentication stores it encrypted, profiled reads it as text. */
    const bool decrypt = slot->encoded && !encoded, encrypt = is_passcode(type) && !slot->encoded && encoded;
    if (decrypt && slot->len <= V2_EXTRA) return ACM_INVALID;
    size_t len = decrypt ? slot->len - V2_EXTRA : encrypt ? slot->len + V2_EXTRA : slot->len;
    if (in[28]) {
        if (room < 4) return ACM_INVALID;
        put32(out, (uint32_t)len);
        *outSize = 4;
        return ACM_OK;
    }
    if (room < len) return ACM_OVERFLOW;
    if (decrypt) {
        const AcmSlot *seed = slot_of(c, DATA_SEED);
        if (!seed || !acm_decrypt_transport_v2(c->handle, seed->bytes, slot->bytes, slot->len, out, room, &len)) return ACM_INVALID;
    } else if (encrypt) {
        uint8_t iv[16];
        const AcmSlot *seed = seed_of(s, c, DATA_SEED);
        if (!seed || !s->random(iv, sizeof iv)) return ACM_NO_MEMORY;
        encrypt_transport_v2(c->handle, seed->bytes, iv, slot->bytes, slot->len, out);
    } else {
        memcpy(out, slot->bytes, len);
    }
    *outSize = len;
    if (is_passcode(type) && !encoded) note_plain(s, out, len);
    return ACM_OK;
}

static int32_t get_data(AcmStore *s, AcmContext *c, const uint8_t *in, size_t inSize, uint8_t *out, size_t *outSize, size_t room) {
    const int32_t rc = get_data_form(s, c, in, inSize, out, outSize, room);
    if (rc && inSize >= 28) s->lastData = get32(in + 24);
    return rc;
}

static int32_t environment(AcmStore *s, bool set, const uint8_t *in, size_t inSize, uint8_t *out, size_t *outSize, size_t room) {
    if (inSize < 12) return ACM_INVALID;
    const uint32_t id = get32(in + 8);
    if (id == ENV_POOL) {
        /* How full the pool is; without an answer coreauthd takes it as full and throws away the context of the code just typed. u16: contexts at
         * most, persistent ones at most, in use, disposable in use, persistent in use (we have none), then counts by age that iOS ignores. */
        if (set) return ACM_DENIED;
        if (room < POOL_BYTES) return ACM_OVERFLOW;
        const uint32_t used = acm_store_contexts(s);
        memset(out, 0, POOL_BYTES);
        out[0] = ACM_CONTEXTS;
        out[2] = ACM_CONTEXTS * 3 / 4;
        out[4] = out[6] = (uint8_t)used;
        *outSize = POOL_BYTES;
        return ACM_OK;
    }
    AcmEnv *e = NULL, *spare = NULL;
    for (unsigned i = 0; i < ACM_ENV; ++i) {
        if (s->env[i].used && s->env[i].id == id) e = &s->env[i];
        else if (!s->env[i].used && !spare) spare = &s->env[i];
    }
    if (!set) {
        if (!e) {s->lastType = id; return ACM_NOTHING;}
        if (room < e->len) return ACM_OVERFLOW;
        memcpy(out, e->bytes, e->len);
        *outSize = e->len;
        return ACM_OK;
    }
    if (inSize - 12 > ACM_ENV_BYTES) return ACM_OVERFLOW;
    if (!e) e = spare;
    if (!e) return ACM_NO_MEMORY;
    memset(e, 0, sizeof *e);
    e->used = 1;
    e->id = id;
    e->len = (uint32_t)(inSize - 12);
    memcpy(e->bytes, in + 12, e->len);
    return ACM_OK;
}

static int32_t run(AcmStore *s, uint64_t now, uint8_t command, const uint8_t *in, size_t inSize, uint8_t *out, size_t *outSize, size_t room) {
    AcmContext *c = NULL;
    switch (command) {
    case 0x16:                                  /* a feature question */
        if (room < 1) return ACM_INVALID;
        out[0] = 0;
        *outSize = 1;
        return ACM_OK;
    case 0x01: case 0x24: case 0x34: {          /* create: handle, flags byte, u32 info */
        const size_t n = command == 0x01 ? 17 : 21;
        if (room < n) return ACM_INVALID;
        if (!(c = create(s))) return ACM_NO_MEMORY;
        memset(out, 0, n);
        memcpy(out, c->handle, ACM_HANDLE);
        if (n == 21) out[17] = 1;
        *outSize = n;
        return ACM_OK;
    }
    case 0x19: return environment(s, false, in, inSize, out, outSize, room);
    case 0x2c: return environment(s, true, in, inSize, out, outSize, room);
    case 0x02: case 0x03: case 0x04: case 0x06: case 0x09: case 0x12: case 0x13: case 0x25: case 0x28: case 0x29: case 0x33:
        break;
    case 0x05: case 0x0f:                       /* add or replace a credential: only the keystore may say that one is there */
        if (inSize >= 28) s->lastType = get32(in + 24);
        return ACM_UNSUPPORTED;
    default:
        return ACM_UNSUPPORTED;
    }
    if (inSize < 24) return ACM_INVALID;
    if (command == 0x33) {
        /* The ratchet (Stolen Device Protection) belongs to the secure processor. Its status, {1, 2, 0}: all zero, not armed. */
        if (inSize != 44 || get32(in + 24) || get32(in + 28) != 12 || get32(in + 32) != 1 || get32(in + 36) != 2 || get32(in + 40)) {
            if (inSize >= 40) s->lastType = get32(in + 32) << 16 | (get32(in + 36) & 0xffff);
            return ACM_UNSUPPORTED;
        }
        if (room < 4 + ACM_RATCHET_BYTES) return ACM_OVERFLOW;
        memset(out, 0, 4 + ACM_RATCHET_BYTES);
        put32(out, ACM_RATCHET_BYTES);
        *outSize = 4 + ACM_RATCHET_BYTES;
        return ACM_OK;
    }
    if (!(c = find(s, in + 8))) return command == 0x02 ? ACM_OK : ACM_INVALID;
    switch (command) {
    case 0x02:
        acm_secure_zero(c, sizeof *c);
        return ACM_OK;
    case 0x13: return ACM_OK;
    case 0x12: case 0x25: {                     /* open by handle: u32 valid, flags byte, u32 info */
        const size_t n = command == 0x12 ? 5 : 9;
        if (room < n) return ACM_INVALID;
        memset(out, 0, n);
        out[0] = 1;
        if (n == 9) out[5] = 1;
        *outSize = n;
        return ACM_OK;
    }
    case 0x03: return verify_policy(s, c, now, in, inSize, out, outSize, room);
    case 0x04: {
        if (inSize < 28 || room < 4) return ACM_INVALID;
        const uint32_t type = get32(in + 24);
        put32(out, (type == CRED_PASSCODE || type == CRED_PASSPHRASE) && verified(c, now));
        *outSize = 4;
        return ACM_OK;
    }
    case 0x06: case 0x09: {
        const uint32_t type = inSize >= 28 ? get32(in + 24) : 0;
        if (command == 0x06 || type == CRED_PASSCODE || type == CRED_PASSPHRASE) c->verified = 0;
        return ACM_OK;
    }
    case 0x28: return set_data(s, c, in, inSize);
    case 0x29: return get_data(s, c, in, inSize, out, outSize, room);
    }
    return ACM_UNSUPPORTED;
}

int32_t acm_store_command(AcmStore *s, uint64_t now, const uint8_t *in, size_t inSize, uint8_t *out, size_t *outSize) {
    const size_t room = out && outSize ? *outSize : 0;
    size_t written = 0;
    if (outSize) *outSize = 0;
    if (!in || inSize < 8 || inSize > ACM_MAX_COMMAND) return ACM_INVALID;
    const uint8_t command = in[4];
    const int32_t rc = run(s, now, command, in, inSize, out, &written, room);
    const unsigned n = command < ACM_COMMANDS ? command : 0;        /* 0 is no command: the unknown ones */
    ++s->total;
    ++s->count[n];
    if (rc) {++s->failed[n]; s->rc[n] = rc; written = 0;}
    if (outSize) *outSize = written;
    return rc;
}

int32_t acm_store_passcode(AcmStore *s, const uint8_t handle[ACM_HANDLE], uint8_t *out, size_t cap, size_t *len) {
    *len = 0;
    AcmContext *c = find(s, handle);
    if (!c) {++s->unresolved; return ACM_INVALID;}
    AcmSlot *slot = slot_of(c, DATA_SECURE);
    if (!slot) slot = slot_of(c, DATA_READABLE);
    if (!slot) slot = slot_of(c, DATA_PLAIN);
    if (!slot) {++s->resolved; return ACM_OK;}
    bool ok = false;
    if (slot->encoded) {
        AcmSlot *seed = slot_of(c, DATA_SEED);
        ok = seed && seed->len == SEED_BYTES && acm_decrypt_transport_v2(c->handle, seed->bytes, slot->bytes, slot->len, out, cap, len);
    } else if (slot->len <= cap) {
        memcpy(out, slot->bytes, slot->len);
        *len = slot->len;
        ok = true;
    }
    if (!ok) {*len = 0; ++s->unresolved; return ACM_INVALID;}
    ++s->resolved;
    return ACM_OK;
}

int32_t acm_store_mark_verified(AcmStore *s, uint64_t now, const uint8_t handle[ACM_HANDLE]) {
    AcmContext *c = find(s, handle);
    if (!c) return ACM_INVALID;
    c->verified = 1;
    c->verifiedAt = now;
    ++s->marked;
    return ACM_OK;
}

uint32_t acm_store_contexts(const AcmStore *s) {
    uint32_t n = 0;
    for (unsigned i = 0; i < ACM_CONTEXTS; ++i) n += s->context[i].used;
    return n;
}

int acm_store_row(const AcmStore *s, char *row, size_t size) {
    int used = snprintf(row, size, "[acm] n=%u ctx=%u out=%u code=%u/%u mark=%u pol=%u/%u:%s type=%x data=%x plain=%u%s%s", s->total, acm_store_contexts(s), s->evicted,
                        s->resolved, s->unresolved, s->marked, s->satisfied, s->unsatisfied, s->policy, s->lastType, s->lastData,
                        s->plainLen, s->plainDigits ? "d" : "", s->plainNul ? "z" : "");
    for (unsigned i = 0; i < ACM_COMMANDS && used > 0 && (size_t)used < size; ++i) {
        if (!s->count[i]) continue;
        const int n = s->failed[i] ? snprintf(row + used, size - (size_t)used, " %x:%u/%u(%x)", i, s->count[i], s->failed[i], (unsigned)s->rc[i])
                                   : snprintf(row + used, size - (size_t)used, " %x:%u", i, s->count[i]);
        if (n <= 0) break;
        used += n;
    }
    return used;
}
