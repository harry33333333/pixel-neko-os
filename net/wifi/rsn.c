/*
 * WPA2-PSK (RSN) implementation for the 802.11 core.
 *
 * Self contained SHA-1, SHA-256, HMAC, PBKDF2, AES-128, AES-CMAC,
 * AES Key Wrap and AES-128-CCMP (RFC 3610 CCM).  No libc or external
 * crypto library is used.  WPA3-SAE and 802.11w PMF entry points are
 * reserved but intentionally return "not supported" for now.
 */
#include "wifi_internal.h"
#include "cpu.h"
#include "random.h"
#include "log.h"

/* ------------------------------------------------------------------ */
/* SHA-1                                                              */
/* ------------------------------------------------------------------ */
typedef struct {
    uint32_t state[5];
    uint64_t count;
    uint8_t  buf[64];
} sha1_ctx_t;

static uint32_t rol32(uint32_t v, int n) {
    return (v << n) | (v >> (32 - n));
}
static uint32_t ror32(uint32_t v, int n) {
    return (v >> n) | (v << (32 - n));
}

static void sha1_transform(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 80; i++) {
        w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = t;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
}

static void sha1_init(sha1_ctx_t* c) {
    c->state[0] = 0x67452301u; c->state[1] = 0xEFCDAB89u;
    c->state[2] = 0x98BADCFEu; c->state[3] = 0x10325476u;
    c->state[4] = 0xC3D2E1F0u; c->count = 0;
}

static void sha1_update(sha1_ctx_t* c, const uint8_t* data, size_t len) {
    size_t idx = (size_t)(c->count & 63);
    c->count += len;
    while (len) {
        size_t take = 64 - idx;
        if (take > len) take = len;
        memcpy(c->buf + idx, data, take);
        idx += take; data += take; len -= take;
        if (idx == 64) { sha1_transform(c->state, c->buf); idx = 0; }
    }
}

static void sha1_final(sha1_ctx_t* c, uint8_t out[20]) {
    uint64_t bits = c->count * 8;
    uint8_t pad = 0x80;
    sha1_update(c, &pad, 1);
    uint8_t zero = 0;
    while ((c->count & 63) != 56) sha1_update(c, &zero, 1);
    uint8_t lenbuf[8];
    for (int i = 0; i < 8; i++) lenbuf[i] = (uint8_t)(bits >> (56 - i * 8));
    sha1_update(c, lenbuf, 8);
    for (int i = 0; i < 5; i++) {
        out[i * 4] = (uint8_t)(c->state[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->state[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->state[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(c->state[i]);
    }
}

/* ------------------------------------------------------------------ */
/* SHA-256                                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    uint32_t state[8];
    uint64_t count;
    uint8_t  buf[64];
} sha256_ctx_t;

static const uint32_t sha256_k[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static void sha256_transform(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + sha256_k[i] + w[i];
        uint32_t s0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

static void sha256_init(sha256_ctx_t* c) {
    c->state[0] = 0x6a09e667u; c->state[1] = 0xbb67ae85u;
    c->state[2] = 0x3c6ef372u; c->state[3] = 0xa54ff53au;
    c->state[4] = 0x510e527fu; c->state[5] = 0x9b05688cu;
    c->state[6] = 0x1f83d9abu; c->state[7] = 0x5be0cd19u;
    c->count = 0;
}

static void sha256_update(sha256_ctx_t* c, const uint8_t* data, size_t len) {
    size_t idx = (size_t)(c->count & 63);
    c->count += len;
    while (len) {
        size_t take = 64 - idx;
        if (take > len) take = len;
        memcpy(c->buf + idx, data, take);
        idx += take; data += take; len -= take;
        if (idx == 64) { sha256_transform(c->state, c->buf); idx = 0; }
    }
}

static void sha256_final(sha256_ctx_t* c, uint8_t out[32]) {
    uint64_t bits = c->count * 8;
    uint8_t pad = 0x80;
    sha256_update(c, &pad, 1);
    uint8_t zero = 0;
    while ((c->count & 63) != 56) sha256_update(c, &zero, 1);
    uint8_t lenbuf[8];
    for (int i = 0; i < 8; i++) lenbuf[i] = (uint8_t)(bits >> (56 - i * 8));
    sha256_update(c, lenbuf, 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(c->state[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->state[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->state[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(c->state[i]);
    }
}

static void hmac_sha1(const uint8_t* key, size_t key_len,
                      const uint8_t* data, size_t len, uint8_t out[20]) {
    uint8_t k[64];
    memset(k, 0, sizeof(k));
    if (key_len > 64) {
        sha1_ctx_t t;
        sha1_init(&t); sha1_update(&t, key, key_len);
        sha1_final(&t, k);
    } else if (key_len) {
        memcpy(k, key, key_len);
    }
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }
    sha1_ctx_t c;
    sha1_init(&c); sha1_update(&c, ipad, 64);
    sha1_update(&c, data, len);
    uint8_t inner[20]; sha1_final(&c, inner);
    sha1_init(&c); sha1_update(&c, opad, 64);
    sha1_update(&c, inner, 20);
    sha1_final(&c, out);
    memset(k, 0, sizeof(k));
    memset(ipad, 0, sizeof(ipad));
    memset(opad, 0, sizeof(opad));
}

static void hmac_sha256(const uint8_t* key, size_t key_len,
                        const uint8_t* data, size_t len, uint8_t out[32]) {
    uint8_t k[64];
    memset(k, 0, sizeof(k));
    if (key_len > 64) {
        sha256_ctx_t t;
        sha256_init(&t); sha256_update(&t, key, key_len);
        sha256_final(&t, k);
    } else if (key_len) {
        memcpy(k, key, key_len);
    }
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }
    sha256_ctx_t c;
    sha256_init(&c); sha256_update(&c, ipad, 64);
    sha256_update(&c, data, len);
    uint8_t inner[32]; sha256_final(&c, inner);
    sha256_init(&c); sha256_update(&c, opad, 64);
    sha256_update(&c, inner, 32);
    sha256_final(&c, out);
    memset(k, 0, sizeof(k));
    memset(ipad, 0, sizeof(ipad));
    memset(opad, 0, sizeof(opad));
}

static void pbkdf2_hmac_sha1(const uint8_t* pass, size_t pass_len,
                             const uint8_t* salt, size_t salt_len,
                             uint32_t iterations, uint8_t* out, size_t out_len) {
    uint8_t u[20], t[20];
    uint32_t block = 1;
    size_t done = 0;
    while (done < out_len) {
        uint8_t salt_block[64 + 4];
        size_t sl = salt_len > 64 ? 64 : salt_len;
        memcpy(salt_block, salt, sl);
        salt_block[sl + 0] = (uint8_t)(block >> 24);
        salt_block[sl + 1] = (uint8_t)(block >> 16);
        salt_block[sl + 2] = (uint8_t)(block >> 8);
        salt_block[sl + 3] = (uint8_t)block;
        hmac_sha1(pass, pass_len, salt_block, sl + 4, u);
        memcpy(t, u, 20);
        for (uint32_t i = 1; i < iterations; i++) {
            hmac_sha1(pass, pass_len, u, 20, u);
            for (int j = 0; j < 20; j++) t[j] ^= u[j];
        }
        size_t take = out_len - done;
        if (take > 20) take = 20;
        memcpy(out + done, t, take);
        done += take;
        block++;
    }
    memset(u, 0, sizeof(u));
    memset(t, 0, sizeof(t));
}

/* ------------------------------------------------------------------ */
/* AES-128                                                            */
/* ------------------------------------------------------------------ */
static const uint8_t aes_sbox[256] = {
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

static const uint8_t aes_inv_sbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

typedef struct {
    uint8_t rk[176];
} aes128_ctx_t;

static uint8_t aes_xtime(uint8_t x) {
    return (uint8_t)((uint8_t)(x << 1) ^ ((x & 0x80) ? 0x1b : 0x00));
}
static uint8_t aes_mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1) r ^= a;
        a = aes_xtime(a);
        b >>= 1;
    }
    return r;
}

static void aes128_init(aes128_ctx_t* c, const uint8_t key[16]) {
    static const uint8_t rcon[11] = {
        0x00,0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36
    };
    memcpy(c->rk, key, 16);
    int bytes = 16;
    int rcon_i = 1;
    uint8_t t[4];
    while (bytes < 176) {
        memcpy(t, c->rk + bytes - 4, 4);
        if ((bytes % 16) == 0) {
            uint8_t tmp = t[0];
            t[0] = aes_sbox[t[1]] ^ rcon[rcon_i++];
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[tmp];
        }
        for (int i = 0; i < 4; i++) {
            c->rk[bytes] = c->rk[bytes - 16] ^ t[i];
            bytes++;
        }
    }
}

static void aes_add_round_key(uint8_t s[16], const uint8_t* rk) {
    for (int i = 0; i < 16; i++) s[i] ^= rk[i];
}

static void aes_shift_rows(uint8_t s[16]) {
    uint8_t t;
    t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
    t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[3]; s[3] = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = t;
}

static void aes_inv_shift_rows(uint8_t s[16]) {
    uint8_t t;
    t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
    t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
}

static void aes_mix_columns(uint8_t s[16]) {
    for (int i = 0; i < 4; i++) {
        uint8_t a = s[i * 4], b = s[i * 4 + 1], c = s[i * 4 + 2], d = s[i * 4 + 3];
        s[i * 4]     = aes_mul(a, 2) ^ aes_mul(b, 3) ^ c ^ d;
        s[i * 4 + 1] = a ^ aes_mul(b, 2) ^ aes_mul(c, 3) ^ d;
        s[i * 4 + 2] = a ^ b ^ aes_mul(c, 2) ^ aes_mul(d, 3);
        s[i * 4 + 3] = aes_mul(a, 3) ^ b ^ c ^ aes_mul(d, 2);
    }
}

static void aes_inv_mix_columns(uint8_t s[16]) {
    for (int i = 0; i < 4; i++) {
        uint8_t a = s[i * 4], b = s[i * 4 + 1], c = s[i * 4 + 2], d = s[i * 4 + 3];
        s[i * 4]     = aes_mul(a, 14) ^ aes_mul(b, 11) ^ aes_mul(c, 13) ^ aes_mul(d, 9);
        s[i * 4 + 1] = aes_mul(a, 9) ^ aes_mul(b, 14) ^ aes_mul(c, 11) ^ aes_mul(d, 13);
        s[i * 4 + 2] = aes_mul(a, 13) ^ aes_mul(b, 9) ^ aes_mul(c, 14) ^ aes_mul(d, 11);
        s[i * 4 + 3] = aes_mul(a, 11) ^ aes_mul(b, 13) ^ aes_mul(c, 9) ^ aes_mul(d, 14);
    }
}

static void aes128_encrypt_block(const aes128_ctx_t* c, const uint8_t in[16],
                                 uint8_t out[16]) {
    uint8_t s[16];
    memcpy(s, in, 16);
    aes_add_round_key(s, c->rk);
    for (int round = 1; round < 10; round++) {
        for (int i = 0; i < 16; i++) s[i] = aes_sbox[s[i]];
        aes_shift_rows(s);
        aes_mix_columns(s);
        aes_add_round_key(s, c->rk + round * 16);
    }
    for (int i = 0; i < 16; i++) s[i] = aes_sbox[s[i]];
    aes_shift_rows(s);
    aes_add_round_key(s, c->rk + 160);
    memcpy(out, s, 16);
}

static void aes128_decrypt_block(const aes128_ctx_t* c, const uint8_t in[16],
                                 uint8_t out[16]) {
    uint8_t s[16];
    memcpy(s, in, 16);
    aes_add_round_key(s, c->rk + 160);
    for (int round = 9; round >= 1; round--) {
        aes_inv_shift_rows(s);
        for (int i = 0; i < 16; i++) s[i] = aes_inv_sbox[s[i]];
        aes_add_round_key(s, c->rk + round * 16);
        aes_inv_mix_columns(s);
    }
    aes_inv_shift_rows(s);
    for (int i = 0; i < 16; i++) s[i] = aes_inv_sbox[s[i]];
    aes_add_round_key(s, c->rk);
    memcpy(out, s, 16);
}

/* ------------------------------------------------------------------ */
/* AES-CMAC (RFC 4493) and AES Key Wrap (RFC 3394)                    */
/* ------------------------------------------------------------------ */
static void aes_cmac_shift(uint8_t out[16], const uint8_t in[16]) {
    uint8_t carry = 0;
    for (int i = 15; i >= 0; i--) {
        uint8_t ncarry = (uint8_t)(in[i] >> 7);
        out[i] = (uint8_t)((in[i] << 1) | carry);
        carry = ncarry;
    }
    if (carry) out[15] ^= 0x87;
}

static void aes_cmac(const uint8_t key[16], const uint8_t* data, size_t len,
                     uint8_t mac[16]) {
    aes128_ctx_t aes;
    aes128_init(&aes, key);
    uint8_t zero[16], l[16], k1[16], k2[16];
    memset(zero, 0, 16);
    aes128_encrypt_block(&aes, zero, l);
    aes_cmac_shift(k1, l);
    aes_cmac_shift(k2, k1);
    size_t n = (len + 15) / 16;
    int complete = (len > 0 && (len % 16) == 0);
    if (n == 0) { n = 1; complete = 0; }
    uint8_t x[16], y[16], block[16];
    memset(x, 0, 16);
    for (size_t i = 0; i < n - 1; i++) {
        for (int j = 0; j < 16; j++) y[j] = x[j] ^ data[i * 16 + j];
        aes128_encrypt_block(&aes, y, x);
    }
    size_t last = (n - 1) * 16;
    size_t rem = len - last;
    memset(block, 0, 16);
    if (rem) memcpy(block, data + last, rem);
    if (complete) {
        for (int j = 0; j < 16; j++) block[j] ^= k1[j];
    } else {
        block[rem] = 0x80;
        for (int j = 0; j < 16; j++) block[j] ^= k2[j];
    }
    for (int j = 0; j < 16; j++) y[j] = x[j] ^ block[j];
    aes128_encrypt_block(&aes, y, mac);
    memset(&aes, 0, sizeof(aes));
}

static int rsn_aes_key_unwrap(const uint8_t kek[16], const uint8_t* in,
                              size_t in_len, uint8_t* out, size_t out_cap) {
    if (!in || !out || in_len < 24 || (in_len % 8) != 0) return -1;
    size_t n = in_len / 8 - 1;
    if (n * 8 > out_cap) return -1;
    aes128_ctx_t aes;
    aes128_init(&aes, kek);
    uint8_t a[8];
    memcpy(a, in, 8);
    uint8_t r[64][8];
    if (n > 64 || n == 0) return -1;
    for (size_t i = 0; i < n; i++) memcpy(r[i], in + 8 + i * 8, 8);
    for (int j = 5; j >= 0; j--) {
        for (size_t i = n; i >= 1; i--) {
            /* RFC 3394 XORs the full 64-bit step counter into A (big endian);
             * truncating it to 8 bits breaks unwrap once n > 42 (t > 255). */
            uint64_t t = (uint64_t)n * (uint64_t)j + i;
            uint8_t block[16];
            for (int k = 0; k < 8; k++)
                block[k] = a[k] ^ (uint8_t)(t >> (56 - k * 8));
            memcpy(block + 8, r[i - 1], 8);
            uint8_t dec[16];
            aes128_decrypt_block(&aes, block, dec);
            memcpy(a, dec, 8);
            memcpy(r[i - 1], dec + 8, 8);
        }
    }
    static const uint8_t iv[8] = { 0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6 };
    if (memcmp(a, iv, 8) != 0) return -1;
    for (size_t i = 0; i < n; i++) memcpy(out + i * 8, r[i], 8);
    memset(&aes, 0, sizeof(aes));
    return (int)(n * 8);
}

/* ------------------------------------------------------------------ */
/* AES-128-CCMP (CCM, RFC 3610)                                       */
/* ------------------------------------------------------------------ */
typedef struct {
    aes128_ctx_t* aes;
    uint8_t x[16];
    uint8_t buf[16];
    size_t fill;
} ccm_mac_t;

static void ccm_mac_init(ccm_mac_t* m, aes128_ctx_t* aes) {
    memset(m->x, 0, 16);
    m->fill = 0;
    m->aes = aes;
}

static void ccm_mac_block(ccm_mac_t* m) {
    for (int i = 0; i < 16; i++) m->x[i] ^= m->buf[i];
    aes128_encrypt_block(m->aes, m->x, m->x);
    m->fill = 0;
}

static void ccm_mac_update(ccm_mac_t* m, const uint8_t* data, size_t len) {
    while (len) {
        size_t take = 16 - m->fill;
        if (take > len) take = len;
        memcpy(m->buf + m->fill, data, take);
        m->fill += take;
        data += take;
        len -= take;
        if (m->fill == 16) ccm_mac_block(m);
    }
}

static void ccm_mac_pad(ccm_mac_t* m) {
    if (m->fill) {
        memset(m->buf + m->fill, 0, 16 - m->fill);
        ccm_mac_block(m);
    }
}

static void ccm_mac_auth(ccm_mac_t* m, const uint8_t b0[16],
                         const uint8_t* aad, size_t aad_len,
                         const uint8_t* data, size_t data_len, uint8_t x[16]) {
    ccm_mac_init(m, m->aes);
    ccm_mac_update(m, b0, 16);
    if (aad_len) {
        uint8_t l[2] = { (uint8_t)(aad_len >> 8), (uint8_t)aad_len };
        ccm_mac_update(m, l, 2);
        ccm_mac_update(m, aad, aad_len);
        ccm_mac_pad(m);
    }
    ccm_mac_update(m, data, data_len);
    ccm_mac_pad(m);
    memcpy(x, m->x, 16);
}

static void ccm_ctr_crypt(aes128_ctx_t* aes, const uint8_t nonce[13],
                          const uint8_t* in, uint8_t* out, size_t len,
                          uint16_t start_counter) {
    uint8_t a[16], s[16];
    uint16_t counter = start_counter;
    size_t off = 0;
    while (off < len) {
        a[0] = 0x01;
        memcpy(a + 1, nonce, 13);
        a[14] = (uint8_t)(counter >> 8);
        a[15] = (uint8_t)counter;
        aes128_encrypt_block(aes, a, s);
        size_t take = len - off;
        if (take > 16) take = 16;
        for (size_t i = 0; i < take; i++) out[off + i] = in[off + i] ^ s[i];
        off += take;
        counter++;
    }
}

static void ccmp_make_nonce(const uint8_t a2[6], uint64_t pn,
                            uint8_t priority, uint8_t nonce[13]) {
    nonce[0] = priority;
    memcpy(nonce + 1, a2, 6);
    nonce[7] = (uint8_t)(pn >> 40);
    nonce[8] = (uint8_t)(pn >> 32);
    nonce[9] = (uint8_t)(pn >> 24);
    nonce[10] = (uint8_t)(pn >> 16);
    nonce[11] = (uint8_t)(pn >> 8);
    nonce[12] = (uint8_t)pn;
}

static int ccmp_ccm_encrypt(const uint8_t key[16], const uint8_t nonce[13],
                            const uint8_t* aad, size_t aad_len,
                            const uint8_t* data, size_t data_len,
                            uint8_t* out, uint8_t mic[8]) {
    if (data_len > 0xFFFF) return -1;
    aes128_ctx_t aes;
    aes128_init(&aes, key);
    uint8_t b0[16], x[16], s0[16], a0[16];
    b0[0] = (uint8_t)((aad_len ? 0x40 : 0x00) | 0x18 | 0x01);
    memcpy(b0 + 1, nonce, 13);
    b0[14] = (uint8_t)(data_len >> 8);
    b0[15] = (uint8_t)data_len;
    ccm_mac_t mac;
    mac.aes = &aes;
    ccm_mac_auth(&mac, b0, aad, aad_len, data, data_len, x);
    a0[0] = 0x01;
    memcpy(a0 + 1, nonce, 13);
    a0[14] = 0;
    a0[15] = 0;
    aes128_encrypt_block(&aes, a0, s0);
    for (int i = 0; i < 8; i++) mic[i] = (uint8_t)(x[i] ^ s0[i]);
    ccm_ctr_crypt(&aes, nonce, data, out, data_len, 1);
    memset(&aes, 0, sizeof(aes));
    return 0;
}

static int ccmp_ccm_decrypt(const uint8_t key[16], const uint8_t nonce[13],
                            const uint8_t* aad, size_t aad_len,
                            const uint8_t* ct, size_t ct_len,
                            const uint8_t mic[8], uint8_t* out, size_t cap) {
    if (ct_len > 0xFFFF || ct_len > cap) return -1;
    aes128_ctx_t aes;
    aes128_init(&aes, key);
    ccm_ctr_crypt(&aes, nonce, ct, out, ct_len, 1);
    uint8_t b0[16], x[16], s0[16], a0[16], calc_mic[8];
    b0[0] = (uint8_t)((aad_len ? 0x40 : 0x00) | 0x18 | 0x01);
    memcpy(b0 + 1, nonce, 13);
    b0[14] = (uint8_t)(ct_len >> 8);
    b0[15] = (uint8_t)ct_len;
    ccm_mac_t mac;
    mac.aes = &aes;
    ccm_mac_auth(&mac, b0, aad, aad_len, out, ct_len, x);
    a0[0] = 0x01;
    memcpy(a0 + 1, nonce, 13);
    a0[14] = 0; a0[15] = 0;
    aes128_encrypt_block(&aes, a0, s0);
    uint8_t diff = 0;
    for (int i = 0; i < 8; i++) {
        calc_mic[i] = (uint8_t)(x[i] ^ s0[i]);
        diff |= (uint8_t)(calc_mic[i] ^ mic[i]);
    }
    memset(&aes, 0, sizeof(aes));
    if (diff) {
        memset(out, 0, ct_len);
        return -1;
    }
    return 0;
}

int rsn_ccmp_encrypt(const uint8_t key[16], const uint8_t* aad, size_t aad_len,
                     const uint8_t* data, size_t data_len, uint64_t pn,
                     uint8_t* out, size_t cap) {
    if (!key || !aad || !data || !out) return -NEKO_EINVAL;
    if (aad_len < 14) return -NEKO_EINVAL;
    if (data_len + 8 > cap) return -NEKO_ENOSPC;
    uint8_t nonce[13];
    ccmp_make_nonce(aad + 8, pn, 0, nonce);
    uint8_t mic[8];
    if (ccmp_ccm_encrypt(key, nonce, aad, aad_len, data, data_len, out, mic) != 0)
        return -NEKO_EINVAL;
    memcpy(out + data_len, mic, 8);
    return (int)(data_len + 8);
}

int rsn_ccmp_decrypt(const uint8_t key[16], const uint8_t* aad, size_t aad_len,
                     const uint8_t* data, size_t data_len, uint64_t pn,
                     uint8_t* out, size_t cap, size_t* out_len) {
    if (!key || !aad || !data || !out || data_len < 8 || aad_len < 14)
        return -NEKO_EINVAL;
    size_t ct_len = data_len - 8;
    if (ct_len > cap) return -NEKO_ENOSPC;
    uint8_t nonce[13];
    ccmp_make_nonce(aad + 8, pn, 0, nonce);
    if (ccmp_ccm_decrypt(key, nonce, aad, aad_len, data, ct_len,
                         data + ct_len, out, cap) != 0)
        return -NEKO_EPERM;
    if (out_len) *out_len = ct_len;
    return 0;
}

/* ------------------------------------------------------------------ */
/* CCMP frame encapsulation / decapsulation                           */
/* ------------------------------------------------------------------ */
static size_t rsn_build_aad(const uint8_t* frame, size_t hdr_len, int protect,
                            uint8_t aad[32], uint8_t* priority) {
    uint8_t fc0 = frame[0];
    uint8_t fc1 = frame[1];
    if (protect) fc1 |= WIFI_FC1_PROTECTED;
    if ((fc0 & WIFI_FC0_TYPE_MASK) != WIFI_FC0_TYPE_DATA) return 0;
    if ((fc1 & (WIFI_FC1_TO_DS | WIFI_FC1_FROM_DS)) ==
        (WIFI_FC1_TO_DS | WIFI_FC1_FROM_DS)) {
        /* Four-address WDS frames are not used on the STA interface. */
        return 0;
    }
    int qos = (fc0 & WIFI_FC0_QOS_MASK) ? 1 : 0;
    if (hdr_len != (size_t)(24 + qos * 2)) return 0;
    aad[0] = fc0 & 0x8f;
    aad[1] = fc1 & 0xc7;
    memcpy(aad + 2, frame + 4, 18);
    aad[20] = frame[22] & 0x0f;
    aad[21] = 0;
    size_t len = 22;
    uint8_t prio = 0;
    if (qos) {
        aad[22] = frame[24] & 0x0f;
        aad[23] = 0;
        prio = frame[24] & 0x0f;
        len = 24;
    }
    if (priority) *priority = prio;
    return len;
}

int rsn_tx_data(wifi_dev_t* dev, const uint8_t* frame, size_t len,
                uint8_t* out, size_t cap) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !frame || !out || len < 24) return -NEKO_EINVAL;
    rsn_state_t* r = &st->rsn;
    if (!r->keys_installed || r->state != RSN_STATE_DONE) return -NEKO_ENOTCONN;
    size_t hdr_len = ieee80211_hdr_len(frame);
    if (hdr_len > len) return -NEKO_EINVAL;
    uint8_t aad[32], priority = 0;
    size_t aad_len = rsn_build_aad(frame, hdr_len, 1, aad, &priority);
    if (!aad_len) return -NEKO_EAFNOSUPPORT;
    size_t plen = len - hdr_len;
    if (plen == 0 || plen > 4096) return -NEKO_EINVAL;
    if (hdr_len + 8 + plen + 8 > cap) return -NEKO_ENOSPC;
    uint64_t pn = r->tx_pn + 1;
    if (pn == 0 || pn > 0xFFFFFFFFFFFFULL) pn = 1;
    r->tx_pn = pn;
    uint8_t nonce[13];
    ccmp_make_nonce(frame + 10, pn, priority, nonce);
    uint8_t mic[8];
    memcpy(out, frame, hdr_len);
    out[1] |= WIFI_FC1_PROTECTED;
    uint8_t* ccmp = out + hdr_len;
    ccmp[0] = (uint8_t)pn;
    ccmp[1] = (uint8_t)(pn >> 8);
    ccmp[2] = 0;
    ccmp[3] = (uint8_t)(0x20 | (r->key_id & 0x03));
    ccmp[4] = (uint8_t)(pn >> 16);
    ccmp[5] = (uint8_t)(pn >> 24);
    ccmp[6] = (uint8_t)(pn >> 32);
    ccmp[7] = (uint8_t)(pn >> 40);
    if (ccmp_ccm_encrypt(r->tk, nonce, aad, aad_len, frame + hdr_len, plen,
                         out + hdr_len + 8, mic) != 0) {
        return -NEKO_EPIPE;
    }
    memcpy(out + hdr_len + 8 + plen, mic, 8);
    return (int)(hdr_len + 8 + plen + 8);
}

int rsn_rx_data(wifi_dev_t* dev, const uint8_t* frame, size_t len,
                uint8_t* out, size_t cap) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !frame || !out || len < 24) return -NEKO_EINVAL;
    rsn_state_t* r = &st->rsn;
    if (!r->keys_installed) return -NEKO_ENOTCONN;
    if (!(frame[1] & WIFI_FC1_PROTECTED)) return -NEKO_EINVAL;
    size_t hdr_len = ieee80211_hdr_len(frame);
    if (hdr_len + 8 + 8 > len) return -NEKO_EINVAL;
    const uint8_t* ccmp = frame + hdr_len;
    if (!(ccmp[3] & 0x20)) return -NEKO_EINVAL;
    int key_id = ccmp[3] & 0x03;
    /* Broadcast/multicast frames from the AP use the group temporal key
     * (GTK) delivered in M3 or the group-key handshake; unicast frames use
     * the pairwise TK.  DHCP Offer/Ack (client sets the broadcast flag) and
     * other group traffic arrive encrypted with the GTK. */
    int group = (frame[4] & 0x01) != 0;
    const uint8_t* ckey = r->tk;
    if (group) {
        if (r->gtk_len < 16) {
            if (!r->gtk_miss_logged) {
                r->gtk_miss_logged = 1;
                log_printf("[WIFI] RSN: group frame before GTK installed "
                           "(keyid=%d) - dropped\n", key_id);
            }
            return -NEKO_ENOTCONN;
        }
        ckey = r->gtk;
    }
    uint64_t pn = (uint64_t)ccmp[0] | ((uint64_t)ccmp[1] << 8) |
                  ((uint64_t)ccmp[4] << 16) | ((uint64_t)ccmp[5] << 24) |
                  ((uint64_t)ccmp[6] << 32) | ((uint64_t)ccmp[7] << 40);
    /* Pairwise and group keys have independent replay counters even when both
     * use key ID 0 (the common case for AP-to-STA CCMP).  Sharing one counter
     * lets broadcast traffic (DHCP Offer/ARP) advance the pairwise PN window
     * and silently discards later, smaller-PN unicast frames (and vice
     * versa). */
    uint64_t* rx_pn = group ? &r->rx_gtk_pn[key_id] : &r->rx_pn[key_id];
    if (pn == 0 || pn <= *rx_pn) return -NEKO_EPERM;
    size_t payload_len = len - hdr_len - 8 - 8;
    if (payload_len == 0) return -NEKO_EINVAL;
    uint8_t aad[32], priority = 0;
    size_t aad_len = rsn_build_aad(frame, hdr_len, 0, aad, &priority);
    if (!aad_len) return -NEKO_EAFNOSUPPORT;
    if (hdr_len + payload_len > cap) return -NEKO_ENOSPC;
    uint8_t plain[2400];
    if (payload_len > sizeof(plain)) return -NEKO_EINVAL;
    uint8_t nonce[13];
    ccmp_make_nonce(frame + 10, pn, priority, nonce);
    if (ccmp_ccm_decrypt(ckey, nonce, aad, aad_len, frame + hdr_len + 8,
                         payload_len, frame + len - 8, plain,
                         sizeof(plain)) != 0) {
        r->rx_decrypt_errors++;
        if (r->rx_decrypt_errors == 1 ||
            (r->rx_decrypt_errors % 16u) == 0u) {
            log_printf("[WIFI] RSN: CCMP decrypt failed (%s keyid=%d "
                       "len=%u errors=%u)\n",
                       group ? "group" : "pairwise", key_id,
                       (unsigned)len, (unsigned)r->rx_decrypt_errors);
        }
        return -NEKO_EPERM;
    }
    *rx_pn = pn;
    memcpy(out, frame, hdr_len);
    out[1] &= (uint8_t)~WIFI_FC1_PROTECTED;
    memcpy(out + hdr_len, plain, payload_len);
    return (int)(hdr_len + payload_len);
}

/* ------------------------------------------------------------------ */
/* RSN IE                                                             */
/* ------------------------------------------------------------------ */
int rsn_build_ie_ex(uint8_t security, uint16_t caps, uint8_t* out, size_t cap) {
    if (security == NEKO_WIFI_SEC_OPEN) return 0;
    if (security != NEKO_WIFI_SEC_WPA2_PSK &&
        security != NEKO_WIFI_SEC_WPA2_SHA256) {
        return -NEKO_EAFNOSUPPORT;
    }
    /* version(2) group(4) pairwise count(2) pairwise(4) akm count(2) akm(4) caps(2) */
    const size_t body = 20;
    if (cap < body + 4) return -NEKO_ENOSPC;
    uint8_t* p = out;
    *p++ = WIFI_IE_RSN;
    *p++ = (uint8_t)body;
    wifi_put_le16(p, 1); p += 2;
    *p++ = 0x00; *p++ = 0x0f; *p++ = 0xac; *p++ = WIFI_CIPHER_TYPE_CCMP;
    wifi_put_le16(p, 1); p += 2;
    *p++ = 0x00; *p++ = 0x0f; *p++ = 0xac; *p++ = WIFI_CIPHER_TYPE_CCMP;
    wifi_put_le16(p, 1); p += 2;
    *p++ = 0x00; *p++ = 0x0f; *p++ = 0xac;
    *p++ = (security == NEKO_WIFI_SEC_WPA2_SHA256) ? WIFI_AKM_PSK_SHA256
                                                   : WIFI_AKM_PSK;
    wifi_put_le16(p, caps); p += 2;
    return (int)(p - out);
}

int rsn_build_ie(uint8_t security, uint8_t* out, size_t cap) {
    return rsn_build_ie_ex(security, 0, out, cap);
}

/* ------------------------------------------------------------------ */
/* WPA2-PSK 4-way handshake                                           */
/* ------------------------------------------------------------------ */
static void rsn_prf(const uint8_t* key, size_t key_len, const char* label,
                    const uint8_t* data, size_t data_len, uint8_t* out,
                    size_t out_len, int use_sha256) {
    size_t done = 0;
    uint8_t counter = 0;
    /* PRF input = label (<= 22 bytes, here "Pairwise key expansion") + NUL +
     * 76 bytes of MAC/nonce data + the 1-byte counter = 100 bytes.  The old
     * 96-byte buffer wrote the counter past the end of msg[] and made the
     * HMAC input for every block after the first read stale stack bytes, so
     * KCK was right but KEK/TK (PTK bytes 20+) were wrong and M3 key data
     * could not be unwrapped. */
    uint8_t msg[128];
    size_t llen = strlen(label);
    if (llen + 1 + data_len + 1 > sizeof(msg)) return;
    while (done < out_len) {
        memcpy(msg, label, llen);
        msg[llen] = 0;
        memcpy(msg + llen + 1, data, data_len);
        msg[llen + 1 + data_len] = counter;
        uint8_t digest[32];
        size_t mlen = llen + 1 + data_len + 1;
        if (use_sha256) {
            hmac_sha256(key, key_len, msg, mlen, digest);
        } else {
            hmac_sha1(key, key_len, msg, mlen, digest);
        }
        size_t take = out_len - done;
        size_t hlen = use_sha256 ? 32 : 20;
        if (take > hlen) take = hlen;
        memcpy(out + done, digest, take);
        done += take;
        counter++;
    }
    memset(msg, 0, sizeof(msg));
}

static void rsn_derive_ptk(rsn_state_t* r) {
    uint8_t data[76];
    const uint8_t* a = r->bssid;
    const uint8_t* b = r->sta;
    int swap = memcmp(a, b, 6) > 0;
    memcpy(data + 0, swap ? b : a, 6);
    memcpy(data + 6, swap ? a : b, 6);
    const uint8_t* na = r->anonce;
    const uint8_t* ns = r->snonce;
    int swapn = memcmp(na, ns, 32) > 0;
    memcpy(data + 12, swapn ? ns : na, 32);
    memcpy(data + 44, swapn ? na : ns, 32);
    rsn_prf(r->pmk, 32, "Pairwise key expansion", data, sizeof(data),
            r->ptk, 48, r->sha256);
    memcpy(r->kck, r->ptk, 16);
    memcpy(r->kek, r->ptk + 16, 16);
    memcpy(r->tk, r->ptk + 32, 16);
}

static void rsn_fill_nonce(uint8_t nonce[32]) {
    random_bytes(nonce, 32);
}

void rsn_handshake_begin(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    rsn_state_t* r = &st->rsn;
    uint8_t pmk[32];
    int had_pmk = r->has_pmk;
    memcpy(pmk, r->pmk, 32);
    uint32_t failures = r->handshake_failures;
    uint8_t security = r->security;
    uint8_t rsn_ie[64];
    uint8_t rsn_ie_len = r->rsn_ie_len;
    uint8_t pmf_active = r->pmf_active;
    memcpy(rsn_ie, r->rsn_ie, sizeof(rsn_ie));
    memset(r, 0, sizeof(*r));
    memcpy(r->pmk, pmk, 32);
    r->has_pmk = had_pmk;
    r->handshake_failures = failures;
    r->security = security;
    r->sha256 = (security == NEKO_WIFI_SEC_WPA2_SHA256);
    r->akm = r->sha256 ? WIFI_AKM_PSK_SHA256 : WIFI_AKM_PSK;
    r->pmf_active = pmf_active;
    r->rsn_ie_len = rsn_ie_len;
    memcpy(r->rsn_ie, rsn_ie, sizeof(rsn_ie));
    r->key_version = r->sha256 ? 3 : 2;
    memcpy(r->bssid, st->mlme.bssid, 6);
    memcpy(r->sta, dev->mac, 6);
    r->active = 1;
    r->state = RSN_STATE_WAIT_M1;
    r->deadline_ns = cpu_monotonic_ns() + 5000ULL * NET_MS;
    rsn_fill_nonce(r->snonce);
    memset(r->anonce, 0, 32);
    memset(r->ptk, 0, sizeof(r->ptk));
    memset(pmk, 0, sizeof(pmk));
}

void rsn_4way_start_pmk(wifi_dev_t* dev, const uint8_t pmk[32],
                        const uint8_t* ssid, uint8_t ssid_len) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !pmk) return;
    rsn_state_t* r = &st->rsn;
    uint8_t ssid_copy[33];
    uint8_t slen = ssid_len > 32 ? 32 : ssid_len;
    memset(ssid_copy, 0, sizeof(ssid_copy));
    if (ssid) memcpy(ssid_copy, ssid, slen);
    uint8_t sec = st->target_security;
    memset(r, 0, sizeof(*r));
    memcpy(r->pmk, pmk, 32);
    r->has_pmk = 1;
    r->security = sec;
    r->sha256 = (sec == NEKO_WIFI_SEC_WPA2_SHA256);
    r->akm = r->sha256 ? WIFI_AKM_PSK_SHA256 : WIFI_AKM_PSK;
    memcpy(r->ssid, ssid_copy, 33);
    r->ssid_len = slen;
    r->rsn_ie_len = (uint8_t)rsn_build_ie(sec, r->rsn_ie, sizeof(r->rsn_ie));
    /* The actual 4-way handshake starts after the association response;
     * starting its timeout here produced a spurious "RSN handshake timeout"
     * while the MLME was still authenticating/associating. */
}

void rsn_reset(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    memset(&st->rsn, 0, sizeof(st->rsn));
    if (dev->connected) {
        /* The caller drives link state; just make sure keys are gone. */
        st->rsn.keys_installed = 0;
    }
}

void rsn_install_keys(wifi_dev_t* dev) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    rsn_state_t* r = &st->rsn;
    if (!r->has_pmk) return;
    r->keys_installed = 1;
    r->tx_pn = 0;
    memset(r->rx_pn, 0, sizeof(r->rx_pn));
    memset(r->rx_gtk_pn, 0, sizeof(r->rx_gtk_pn));
    r->state = RSN_STATE_DONE;
}

void rsn_tick(wifi_dev_t* dev, uint64_t now) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    rsn_state_t* r = &st->rsn;
    if (!r->active || r->state == RSN_STATE_DONE) return;
    if (st->mlme.phase != MLME_WAIT_M1) return;
    if (now < r->deadline_ns) return;
    int fail_state = (int)r->state;
    r->active = 0;
    r->state = RSN_STATE_IDLE;
    r->keys_installed = 0;
    r->handshake_failures++;
    st->last_error = -NEKO_ETIMEDOUT;
    log_printf("[WIFI] RSN handshake timeout on %s (state=%d m1=%u m2=%u m3=%u m4=%u)\n",
               dev->driver[0] ? dev->driver : "wifi", fail_state,
               (unsigned)r->m1_count, (unsigned)r->m2_count,
               (unsigned)r->m3_count, (unsigned)r->m4_count);
    mlme_fail_connection(dev, -NEKO_ETIMEDOUT);
}

static int rsn_send_eapol(wifi_dev_t* dev, const uint8_t* eapol, size_t len) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return -NEKO_EINVAL;
    return wifi_tx_data_frame(dev, st->mlme.bssid, eapol, len,
                              WIFI_ETH_TYPE_EAPOL, 0, 22);
}

static void rsn_compute_mic(rsn_state_t* r, const uint8_t* eapol, size_t len,
                            int version, uint8_t mic[16]) {
    if (version == 3) {
        aes_cmac(r->kck, eapol, len, mic);
    } else {
        uint8_t h[20];
        hmac_sha1(r->kck, 16, eapol, len, h);
        memcpy(mic, h, 16);
    }
}

static int rsn_verify_mic(rsn_state_t* r, const uint8_t* eapol, size_t len,
                          int version, const uint8_t* mic_field) {
    uint8_t copy[512];
    if (len > sizeof(copy) || len < 99) return -1;
    memcpy(copy, eapol, len);
    memset(copy + 81, 0, 16);
    uint8_t calc[16];
    rsn_compute_mic(r, copy, len, version, calc);
    return memcmp(calc, mic_field, 16) == 0 ? 0 : -1;
}

static int rsn_parse_key_data(rsn_state_t* r, const uint8_t* kd, size_t kd_len) {
    size_t pos = 0;
    while (pos + 2 <= kd_len) {
        uint8_t id = kd[pos];
        uint8_t elen = kd[pos + 1];
        if (pos + 2 + elen > kd_len) break;
        const uint8_t* p = kd + pos + 2;
        if (id == 0xDD && elen >= 4) {
            if (p[0] == 0x00 && p[1] == 0x0f && p[2] == 0xac) {
                uint8_t type = p[3];
                if (type == 1 && elen >= 6) {
                    /* GTK KDE: keyid/tx byte, reserved byte, GTK bytes. */
                    size_t glen = elen - 6;
                    if (glen <= sizeof(r->gtk)) {
                        r->gtk_key_id = p[4] & 0x03;
                        memcpy(r->gtk, p + 6, glen);
                        r->gtk_len = (int)glen;
                    }
                }
                /* IGTK (9) / BIGTK KDEs are reserved for PMF support. */
            }
        } else if (id == WIFI_IE_RSN &&
                   (size_t)elen + 2 <= sizeof(r->rsn_ie)) {
            memcpy(r->rsn_ie, kd + pos, (size_t)elen + 2);
            r->rsn_ie_len = (uint8_t)(elen + 2);
        }
        pos += 2 + elen;
    }
    return 0;
}

static void rsn_handle_m1(wifi_dev_t* dev, const uint8_t* eapol, size_t len,
                          uint16_t key_info) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    rsn_state_t* r = &st->rsn;
    log_printf("[WIFI] RSN M1 rx keyinfo=0x%04x replay=%02x%02x%02x%02x%02x%02x%02x%02x\n",
               (unsigned)key_info, eapol[9], eapol[10], eapol[11], eapol[12],
               eapol[13], eapol[14], eapol[15], eapol[16]);
    const uint8_t* nonce = eapol + 17;
    const uint8_t* replay = eapol + 9;
    uint8_t rsn_ie[64];
    uint8_t rsn_ie_len = 0;
    if (st->target_security != NEKO_WIFI_SEC_OPEN) {
        int n = rsn_build_ie_ex(st->target_security,
                                r->pmf_active ? WIFI_RSN_CAP_MFP_CAPABLE : 0,
                                rsn_ie, sizeof(rsn_ie));
        if (n > 0) rsn_ie_len = (uint8_t)n;
    }
    memcpy(r->anonce, nonce, 32);
    memcpy(r->replay_ctr, replay, 8);
    memcpy(r->last_m1_replay, replay, 8);
    r->key_version = key_info & WIFI_KEY_INFO_VERSION_MASK;
    if (r->sha256 && r->key_version == 2) r->key_version = 3;
    rsn_derive_ptk(r);
    /* Build and send M2. */
    uint8_t msg[160];
    memset(msg, 0, sizeof(msg));
    size_t total = 99 + rsn_ie_len;
    msg[0] = 2; /* EAPOL version */
    msg[1] = 3; /* EAPOL-Key */
    wifi_put_be16(msg + 2, (uint16_t)(total - 4));
    msg[4] = 2; /* RSN key descriptor */
    uint16_t info = (uint16_t)((r->key_version & 7) | WIFI_KEY_INFO_KEY_TYPE |
                               WIFI_KEY_INFO_MIC);
    wifi_put_be16(msg + 5, info);
    wifi_put_be16(msg + 7, 16);
    memcpy(msg + 9, replay, 8);
    memcpy(msg + 17, r->snonce, 32);
    wifi_put_be16(msg + 97, rsn_ie_len);
    if (rsn_ie_len) memcpy(msg + 99, rsn_ie, rsn_ie_len);
    uint8_t mic[16];
    rsn_compute_mic(r, msg, total, r->key_version, mic);
    memcpy(msg + 81, mic, 16);
    r->m2_count++;
    r->state = RSN_STATE_WAIT_M3;
    r->active = 1;
    r->deadline_ns = cpu_monotonic_ns() + 4500ULL * NET_MS;
    int tx_rc = rsn_send_eapol(dev, msg, total);
    if (tx_rc != 0) {
        log_printf("[WIFI] RSN: M2 TX failed (%d) - AP will retransmit M1\n", tx_rc);
    } else {
        log_printf("[WIFI] RSN M2 tx (rsn_ie=%u bytes)\n", (unsigned)rsn_ie_len);
    }
    (void)len;
}

static void rsn_handle_m3(wifi_dev_t* dev, const uint8_t* eapol, size_t len,
                          uint16_t key_info) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    rsn_state_t* r = &st->rsn;
    if (r->state != RSN_STATE_WAIT_M3 && r->state != RSN_STATE_DONE) return;
    int version = key_info & WIFI_KEY_INFO_VERSION_MASK;
    if (rsn_verify_mic(r, eapol, len, version, eapol + 81) != 0) {
        log_printf("[WIFI] RSN M3 MIC verify failed (keyinfo=0x%04x ver=%d)\n",
                   (unsigned)key_info, version);
        return;
    }
    /* Replay counter check: accept retransmission of the current M3. */
    if (memcmp(eapol + 9, r->replay_ctr, 8) < 0) return;
    /* Anonce must match the one used to derive the PTK. */
    if (memcmp(eapol + 17, r->anonce, 32) != 0 && !(key_info & WIFI_KEY_INFO_SECURE))
        return;
    uint16_t kd_len = wifi_be16(eapol + 97);
    if ((size_t)kd_len + 99 > len) return;
    const uint8_t* kd = eapol + 99;
    uint8_t plain[256];
    int plain_len = kd_len;
    if (key_info & WIFI_KEY_INFO_ENC_KEY_DATA) {
        if ((kd_len % 8) != 0 || kd_len < 16 || kd_len > sizeof(plain)) return;
        plain_len = rsn_aes_key_unwrap(r->kek, kd, kd_len, plain, sizeof(plain));
        if (plain_len < 0) {
            log_printf("[WIFI] RSN: key data unwrap failed (keyinfo=0x%04x "
                       "kd=%u)\n", (unsigned)key_info, (unsigned)kd_len);
            return;
        }
    } else {
        if (kd_len > sizeof(plain)) return;
        memcpy(plain, kd, kd_len);
    }
    rsn_parse_key_data(r, plain, (size_t)plain_len);
    memcpy(r->replay_ctr, eapol + 9, 8);
    log_printf("[WIFI] RSN M3 rx keyinfo=0x%04x kd=%u gtk_len=%d\n",
               (unsigned)key_info, (unsigned)kd_len, r->gtk_len);
    /* Build and send M4. */
    uint8_t msg[128];
    memset(msg, 0, sizeof(msg));
    msg[0] = 2; msg[1] = 3;
    wifi_put_be16(msg + 2, 95);
    msg[4] = 2;
    uint16_t info = (uint16_t)((version & 7) | WIFI_KEY_INFO_KEY_TYPE |
                               WIFI_KEY_INFO_MIC | WIFI_KEY_INFO_SECURE);
    wifi_put_be16(msg + 5, info);
    wifi_put_be16(msg + 7, 16);
    memcpy(msg + 9, eapol + 9, 8);
    uint8_t mic[16];
    rsn_compute_mic(r, msg, 99, version, mic);
    memcpy(msg + 81, mic, 16);
    r->m4_count++;
    int tx_rc = rsn_send_eapol(dev, msg, 99);
    if (tx_rc != 0) {
        log_printf("[WIFI] RSN: M4 TX failed (%d) - M3 will be retried\n", tx_rc);
        return;
    }
    rsn_install_keys(dev);
    dev->connected = 1;
    dev->rssi = st->mlme.last_rssi;
    st->connecting = 0;
    st->last_error = 0;
    st->last_status = 0;
    st->connected_ns = cpu_monotonic_ns();
    memcpy(dev->ssid, st->mlme.ssid, 33);
    dev->ssid_len = st->mlme.ssid_len;
    dev->security = st->target_security;
    log_printf("[WIFI] RSN 4-way handshake complete (SSID=%s, M4 tx)\n",
               st->mlme.ssid[0] ? st->mlme.ssid : "?");
}

static void rsn_handle_group_m1(wifi_dev_t* dev, const uint8_t* eapol,
                                size_t len, uint16_t key_info) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st) return;
    rsn_state_t* r = &st->rsn;
    log_printf("[WIFI] RSN group-key message rx keyinfo=0x%04x\n",
               (unsigned)key_info);
    int version = key_info & WIFI_KEY_INFO_VERSION_MASK;
    if (rsn_verify_mic(r, eapol, len, version, eapol + 81) != 0) {
        log_printf("[WIFI] RSN group-key MIC verify failed\n");
        return;
    }
    uint16_t kd_len = wifi_be16(eapol + 97);
    if ((size_t)kd_len + 99 > len) return;
    uint8_t plain[256];
    int plain_len = kd_len;
    if (key_info & WIFI_KEY_INFO_ENC_KEY_DATA) {
        if ((kd_len % 8) != 0 || kd_len < 16 || kd_len > sizeof(plain)) return;
        plain_len = rsn_aes_key_unwrap(r->kek, eapol + 99, kd_len, plain, sizeof(plain));
        if (plain_len < 0) return;
    } else {
        if (kd_len > sizeof(plain)) return;
        memcpy(plain, eapol + 99, kd_len);
    }
    rsn_parse_key_data(r, plain, (size_t)plain_len);
    /* Group Message 2 (ACK without pairwise, MIC + secure). */
    uint8_t msg[128];
    memset(msg, 0, sizeof(msg));
    msg[0] = 2; msg[1] = 3;
    wifi_put_be16(msg + 2, 95);
    msg[4] = 2;
    uint16_t info = (uint16_t)((version & 7) | WIFI_KEY_INFO_MIC |
                               WIFI_KEY_INFO_SECURE);
    wifi_put_be16(msg + 5, info);
    wifi_put_be16(msg + 7, 16);
    memcpy(msg + 9, eapol + 9, 8);
    uint8_t mic[16];
    rsn_compute_mic(r, msg, 99, version, mic);
    memcpy(msg + 81, mic, 16);
    int tx_rc = rsn_send_eapol(dev, msg, 99);
    if (tx_rc != 0) {
        log_printf("[WIFI] RSN: group-key ACK TX failed (%d)\n", tx_rc);
    } else {
        log_printf("[WIFI] RSN group-key ACK tx (gtk_len=%d keyid=%d)\n",
                   r->gtk_len, r->gtk_key_id);
    }
}

int rsn_rx_eapol(wifi_dev_t* dev, const uint8_t* frame, size_t len) {
    wifi_state_t* st = wifi_state_for_dev(dev);
    if (!st || !frame) return -NEKO_EINVAL;
    rsn_state_t* r = &st->rsn;
    size_t hdr_len = ieee80211_hdr_len(frame);
    if (hdr_len + WIFI_LLC_SNAP_LEN + 4 > len) return -NEKO_EINVAL;
    const uint8_t* llc = frame + hdr_len;
    static const uint8_t snap[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };
    if (memcmp(llc, snap, 6) != 0) return -NEKO_EINVAL;
    uint16_t ethertype = wifi_be16(llc + 6);
    if (ethertype != WIFI_ETH_TYPE_EAPOL) return -NEKO_EINVAL;
    const uint8_t* eapol = llc + 8;
    size_t eapol_len = len - hdr_len - 8;
    if (eapol_len < 99) return -NEKO_EINVAL;
    if (eapol[1] != 3) return -NEKO_EINVAL; /* EAPOL-Key only */
    uint16_t body_len = wifi_be16(eapol + 2);
    if ((size_t)body_len + 4 > eapol_len) return -NEKO_EINVAL;
    eapol_len = (size_t)body_len + 4;
    if (eapol[4] != 2) return -NEKO_EAFNOSUPPORT; /* RSN key descriptor */
    uint16_t key_info = wifi_be16(eapol + 5);
    uint16_t key_len = wifi_be16(eapol + 7);
    if (key_len != 0 && key_len != 16) {
        st->last_error = -NEKO_EAFNOSUPPORT;
        return -NEKO_EAFNOSUPPORT;
    }
    if (!r->has_pmk) return -NEKO_EINVAL;
    if (key_info & WIFI_KEY_INFO_REQUEST) {
        /* M1? An EAPOL-Key Request may be sent for rekey; ignore. */
        return 0;
    }
    int ack = (key_info & WIFI_KEY_INFO_ACK) != 0;
    int mic = (key_info & WIFI_KEY_INFO_MIC) != 0;
    int pairwise = (key_info & WIFI_KEY_INFO_KEY_TYPE) != 0;
    if (ack && pairwise && !mic) {
        r->m1_count++;
        rsn_handle_m1(dev, eapol, eapol_len, key_info);
        return 0;
    }
    if (ack && pairwise && mic) {
        r->m3_count++;
        rsn_handle_m3(dev, eapol, eapol_len, key_info);
        return 0;
    }
    if (ack && !pairwise && mic) {
        rsn_handle_group_m1(dev, eapol, eapol_len, key_info);
        return 0;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public PMK helpers                                                 */
/* ------------------------------------------------------------------ */
int wifi_derive_pmk(const char* password, const uint8_t* ssid, uint8_t ssid_len,
                    uint8_t pmk[32]) {
    if (!password || !ssid || !pmk) return -NEKO_EINVAL;
    if (ssid_len == 0 || ssid_len > WIFI_MAX_SSID_LEN) return -NEKO_EINVAL;
    size_t plen = strlen(password);
    if (plen < 8 || plen > 63) return -NEKO_EINVAL;
    pbkdf2_hmac_sha1((const uint8_t*)password, plen, ssid, ssid_len, 4096, pmk, 32);
    return 0;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int rsn_pmk_from_hex(const char* hex, uint8_t pmk[32]) {
    if (!hex) return -NEKO_EINVAL;
    size_t len = strlen(hex);
    if (len != 64) return -NEKO_EINVAL;
    for (int i = 0; i < 32; i++) {
        int hi = hex_nibble(hex[i * 2]);
        int lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -NEKO_EINVAL;
        pmk[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

int wifi_rsn_pmk_hex(const char* ssid, const char* password, char out_hex[65]) {
    if (!ssid || !password || !out_hex) return -NEKO_EINVAL;
    uint8_t pmk[32];
    int rc = wifi_derive_pmk(password, (const uint8_t*)ssid,
                             (uint8_t)strlen(ssid), pmk);
    if (rc < 0) return rc;
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i * 2] = hex[pmk[i] >> 4];
        out_hex[i * 2 + 1] = hex[pmk[i] & 0x0f];
    }
    out_hex[64] = '\0';
    memset(pmk, 0, sizeof(pmk));
    return 0;
}
