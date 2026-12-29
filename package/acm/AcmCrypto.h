/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The credential manager's transport encryption, unchanged from TongHuaQWQ/MinimalAppleACM 4869843 (MinimalAppleACMRegistry.c):
 * key = HKDF-SHA256(salt = context handle, ikm = seed, info = "acm_transport"), AES-256-GCM with a 16-byte IV. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ---------------- Pure-integer HKDF-SHA256 + AES-256-GCM (dataType=7 v2) ---------------- */
static void acm_secure_zero(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) *p++ = 0u;
}

static int acm_ct_memeq(const uint8_t *a, const uint8_t *b, size_t len) {
    uint8_t diff = 0u;
    for (size_t i = 0; i < len; ++i) diff |= (uint8_t)(a[i] ^ b[i]);
    return diff == 0u;
}

static inline uint32_t acm_rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32u - n));
}

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  data[64];
    size_t   datalen;
} AcmSha256Ctx;

static const uint32_t kAcmSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static void acm_sha256_transform(AcmSha256Ctx *ctx, const uint8_t block[64]) {
    uint32_t m[64];
    for (int i = 0; i < 16; ++i) {
        m[i] = ((uint32_t)block[i * 4 + 0] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8)  | ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = acm_rotr32(m[i - 15], 7) ^ acm_rotr32(m[i - 15], 18) ^ (m[i - 15] >> 3);
        uint32_t s1 = acm_rotr32(m[i - 2], 17) ^ acm_rotr32(m[i - 2], 19) ^ (m[i - 2] >> 10);
        m[i] = m[i - 16] + s0 + m[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = acm_rotr32(e, 6) ^ acm_rotr32(e, 11) ^ acm_rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + kAcmSha256K[i] + m[i];
        uint32_t S0 = acm_rotr32(a, 2) ^ acm_rotr32(a, 13) ^ acm_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void acm_sha256_init(AcmSha256Ctx *ctx) {
    ctx->datalen = 0u; ctx->bitlen = 0u;
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
}

static void acm_sha256_update(AcmSha256Ctx *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64u) {
            acm_sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512u;
            ctx->datalen = 0u;
        }
    }
}

static void acm_sha256_final(AcmSha256Ctx *ctx, uint8_t out[32]) {
    size_t i = ctx->datalen;
    ctx->bitlen += (uint64_t)ctx->datalen * 8u;
    ctx->data[i++] = 0x80u;
    if (i > 56u) {
        while (i < 64u) ctx->data[i++] = 0u;
        acm_sha256_transform(ctx, ctx->data);
        i = 0u;
    }
    while (i < 56u) ctx->data[i++] = 0u;
    for (int j = 7; j >= 0; --j) ctx->data[56 + (7 - j)] = (uint8_t)((ctx->bitlen >> (j * 8)) & 0xffu);
    acm_sha256_transform(ctx, ctx->data);
    for (int j = 0; j < 8; ++j) {
        out[j * 4 + 0] = (uint8_t)((ctx->state[j] >> 24) & 0xffu);
        out[j * 4 + 1] = (uint8_t)((ctx->state[j] >> 16) & 0xffu);
        out[j * 4 + 2] = (uint8_t)((ctx->state[j] >> 8) & 0xffu);
        out[j * 4 + 3] = (uint8_t)(ctx->state[j] & 0xffu);
    }
}

static void acm_hmac_sha256(const uint8_t *key, size_t keyLen,
                            const uint8_t *m1, size_t l1,
                            const uint8_t *m2, size_t l2,
                            uint8_t out[32]) {
    uint8_t kpad[64], ipad[64], opad[64], inner[32];
    memset(kpad, 0, sizeof(kpad));
    if (keyLen > 64u) {
        AcmSha256Ctx kc; acm_sha256_init(&kc); acm_sha256_update(&kc, key, keyLen); acm_sha256_final(&kc, kpad);
    } else if (keyLen > 0u) {
        memcpy(kpad, key, keyLen);
    }
    for (size_t i = 0; i < 64u; ++i) { ipad[i] = (uint8_t)(kpad[i] ^ 0x36u); opad[i] = (uint8_t)(kpad[i] ^ 0x5cu); }
    AcmSha256Ctx ic; acm_sha256_init(&ic); acm_sha256_update(&ic, ipad, 64u);
    if (m1 && l1) acm_sha256_update(&ic, m1, l1);
    if (m2 && l2) acm_sha256_update(&ic, m2, l2);
    acm_sha256_final(&ic, inner);
    AcmSha256Ctx oc; acm_sha256_init(&oc); acm_sha256_update(&oc, opad, 64u); acm_sha256_update(&oc, inner, 32u);
    acm_sha256_final(&oc, out);
    acm_secure_zero(kpad, sizeof(kpad)); acm_secure_zero(ipad, sizeof(ipad));
    acm_secure_zero(opad, sizeof(opad)); acm_secure_zero(inner, sizeof(inner));
}

/* Compact pure-integer AES-256 encrypt block + GHASH + AES-256-GCM decrypt */
static const uint8_t kAcmAesSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static uint8_t acm_xtime(uint8_t x) {
    return (uint8_t)((x << 1) ^ ((x & 0x80u) ? 0x1bu : 0x00u));
}

static void acm_aes256_expand_key(const uint8_t key[32], uint8_t rk[240]) {
    static const uint8_t kRcon[8] = { 0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80 };
    memcpy(rk, key, 32u);
    size_t i = 32u;
    unsigned rconIdx = 0u;
    while (i < 240u) {
        uint8_t t[4] = { rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1] };
        if ((i % 32u) == 0u) {
            uint8_t tmp = t[0];
            t[0] = (uint8_t)(kAcmAesSbox[t[1]] ^ kRcon[rconIdx++]);
            t[1] = kAcmAesSbox[t[2]];
            t[2] = kAcmAesSbox[t[3]];
            t[3] = kAcmAesSbox[tmp];
        } else if ((i % 32u) == 16u) {
            t[0] = kAcmAesSbox[t[0]]; t[1] = kAcmAesSbox[t[1]];
            t[2] = kAcmAesSbox[t[2]]; t[3] = kAcmAesSbox[t[3]];
        }
        for (size_t j = 0; j < 4u; ++j) {
            rk[i] = (uint8_t)(rk[i - 32u] ^ t[j]);
            i++;
        }
    }
}

static void acm_aes256_encrypt_block(const uint8_t rk[240], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (int i = 0; i < 16; ++i) s[i] = (uint8_t)(in[i] ^ rk[i]);
    for (int round = 1; round <= 14; ++round) {
        for (int i = 0; i < 16; ++i) s[i] = kAcmAesSbox[s[i]];
        uint8_t t;
        t = s[1];  s[1] = s[5];   s[5] = s[9];   s[9] = s[13];  s[13] = t;
        t = s[2];  s[2] = s[10];  s[10] = t;     t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[15]; s[15] = s[11]; s[11] = s[7];  s[7] = s[3];   s[3] = t;
        if (round < 14) {
            for (int c = 0; c < 4; ++c) {
                int idx = c * 4;
                uint8_t a0 = s[idx], a1 = s[idx + 1], a2 = s[idx + 2], a3 = s[idx + 3];
                uint8_t xr = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
                s[idx + 0] ^= (uint8_t)(xr ^ acm_xtime((uint8_t)(a0 ^ a1)));
                s[idx + 1] ^= (uint8_t)(xr ^ acm_xtime((uint8_t)(a1 ^ a2)));
                s[idx + 2] ^= (uint8_t)(xr ^ acm_xtime((uint8_t)(a2 ^ a3)));
                s[idx + 3] ^= (uint8_t)(xr ^ acm_xtime((uint8_t)(a3 ^ a0)));
            }
        }
        const uint8_t *k = rk + round * 16;
        for (int i = 0; i < 16; ++i) s[i] ^= k[i];
    }
    memcpy(out, s, 16u);
    acm_secure_zero(s, sizeof(s));
}

static void acm_gcm_mult(uint8_t x[16], const uint8_t h[16]) {
    uint8_t z[16], v[16];
    memset(z, 0, sizeof(z));
    memcpy(v, h, sizeof(v));
    for (int i = 0; i < 16; ++i) {
        for (int bit = 7; bit >= 0; --bit) {
            if ((x[i] >> bit) & 1u) {
                for (int j = 0; j < 16; ++j) z[j] ^= v[j];
            }
            uint8_t lsb = (uint8_t)(v[15] & 1u);
            for (int j = 15; j > 0; --j) v[j] = (uint8_t)((v[j] >> 1) | ((v[j - 1] & 1u) << 7));
            v[0] >>= 1;
            if (lsb) v[0] ^= 0xe1u;
        }
    }
    memcpy(x, z, 16u);
}

static void acm_gcm_ghash_update(uint8_t y[16], const uint8_t h[16], const uint8_t *data, size_t len) {
    size_t off = 0u;
    while (off < len) {
        uint8_t blk[16];
        memset(blk, 0, sizeof(blk));
        size_t chunk = (len - off < 16u) ? (len - off) : 16u;
        memcpy(blk, data + off, chunk);
        for (int i = 0; i < 16; ++i) y[i] ^= blk[i];
        acm_gcm_mult(y, h);
        off += chunk;
    }
}

static void acm_put_be64(uint8_t out[8], uint64_t v) {
    for (int i = 0; i < 8; ++i) out[i] = (uint8_t)((v >> (56 - i * 8)) & 0xffu);
}

static void acm_gcm_inc32(uint8_t ctr[16]) {
    uint32_t v = ((uint32_t)ctr[12] << 24) | ((uint32_t)ctr[13] << 16) |
                 ((uint32_t)ctr[14] << 8)  | ((uint32_t)ctr[15]);
    v++;
    ctr[12] = (uint8_t)((v >> 24) & 0xffu);
    ctr[13] = (uint8_t)((v >> 16) & 0xffu);
    ctr[14] = (uint8_t)((v >> 8) & 0xffu);
    ctr[15] = (uint8_t)(v & 0xffu);
}

/*
 * Decrypt LocalAuthenticationCore `ACMDecryptDataEx` v2 (`dataType=7`):
 *   key = HKDF-SHA256(salt=handle[16], ikm=seed[32], info="acm_transport")
 *   blob = [0x02][iv16][ciphertext][tag16] (AES-256-GCM, 16B IV, empty AAD)
 */
static int acm_decrypt_transport_v2(const uint8_t handle[16],
                                    const uint8_t seed[32],
                                    const uint8_t *blob,
                                    size_t blobLen,
                                    uint8_t *outPlain,
                                    size_t outCap,
                                    size_t *outLen) {
    if (!handle || !seed || !blob || !outPlain || !outLen || blobLen < 34u || blob[0] != 0x02u) {
        return 0;
    }
    size_t plainLen = blobLen - 33u;
    if (plainLen == 0u || plainLen > outCap) {
        return 0;
    }

    const uint8_t *iv = blob + 1u;
    const uint8_t *ct = blob + 17u;
    const uint8_t *tag = blob + 17u + plainLen;

    static const uint8_t kInfo[14] = {
        'a','c','m','_','t','r','a','n','s','p','o','r','t', 0x01u
    };
    uint8_t prk[32], aesKey[32], rk[240];
    acm_hmac_sha256(handle, 16u, seed, 32u, NULL, 0u, prk);
    acm_hmac_sha256(prk, 32u, kInfo, sizeof(kInfo), NULL, 0u, aesKey);
    acm_aes256_expand_key(aesKey, rk);

    uint8_t zero[16], h[16], j0[16], lenBlk[16], sTag[16], eJ0[16];
    memset(zero, 0, sizeof(zero));
    acm_aes256_encrypt_block(rk, zero, h);

    /* J0 = GHASH(H, iv16 || 0^64 || 128) */
    memset(j0, 0, sizeof(j0));
    acm_gcm_ghash_update(j0, h, iv, 16u);
    memset(lenBlk, 0, sizeof(lenBlk));
    acm_put_be64(lenBlk + 8, 128ULL);
    acm_gcm_ghash_update(j0, h, lenBlk, 16u);

    /* Authenticate ciphertext (empty AAD): tag = AES(J0) ^ GHASH(H, ct || 0^64 || bitlen(ct)) */
    memset(sTag, 0, sizeof(sTag));
    acm_gcm_ghash_update(sTag, h, ct, plainLen);
    memset(lenBlk, 0, sizeof(lenBlk));
    acm_put_be64(lenBlk + 8, (uint64_t)plainLen * 8ULL);
    acm_gcm_ghash_update(sTag, h, lenBlk, 16u);
    acm_aes256_encrypt_block(rk, j0, eJ0);
    for (int i = 0; i < 16; ++i) sTag[i] ^= eJ0[i];

    int ok = acm_ct_memeq(sTag, tag, 16u);
    if (ok) {
        uint8_t ctr[16], ks[16];
        memcpy(ctr, j0, 16u);
        size_t off = 0u;
        while (off < plainLen) {
            acm_gcm_inc32(ctr);
            acm_aes256_encrypt_block(rk, ctr, ks);
            size_t chunk = (plainLen - off < 16u) ? (plainLen - off) : 16u;
            for (size_t i = 0; i < chunk; ++i) {
                outPlain[off + i] = (uint8_t)(ct[off + i] ^ ks[i]);
            }
            off += chunk;
        }
        *outLen = plainLen;
        acm_secure_zero(ctr, sizeof(ctr));
        acm_secure_zero(ks, sizeof(ks));
    }

    acm_secure_zero(prk, sizeof(prk));
    acm_secure_zero(aesKey, sizeof(aesKey));
    acm_secure_zero(rk, sizeof(rk));
    acm_secure_zero(h, sizeof(h));
    acm_secure_zero(j0, sizeof(j0));
    acm_secure_zero(sTag, sizeof(sTag));
    acm_secure_zero(eJ0, sizeof(eJ0));
    return ok;
}

