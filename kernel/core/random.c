#include "random.h"
#include "string.h"
#include "cpu.h"
#include "spinlock.h"

/* ------------------------------------------------------------------ */
/* SHA-256                                                             */
/* ------------------------------------------------------------------ */
typedef struct {
    uint32_t h[8];
    uint64_t bits;
    uint8_t  block[64];
    size_t   used;
} sha256_ctx_t;

static const uint32_t sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void sha256_transform(sha256_ctx_t* c, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], hh = c->h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + sha256_k[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += hh;
}

static void sha256_init(sha256_ctx_t* c) {
    c->h[0] = 0x6a09e667u; c->h[1] = 0xbb67ae85u; c->h[2] = 0x3c6ef372u; c->h[3] = 0xa54ff53au;
    c->h[4] = 0x510e527fu; c->h[5] = 0x9b05688cu; c->h[6] = 0x1f83d9abu; c->h[7] = 0x5be0cd19u;
    c->bits = 0;
    c->used = 0;
}

static void sha256_update(sha256_ctx_t* c, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    c->bits += (uint64_t)len * 8u;
    while (len--) {
        c->block[c->used++] = *p++;
        if (c->used == 64) {
            sha256_transform(c, c->block);
            c->used = 0;
        }
    }
}

static void sha256_final(sha256_ctx_t* c, uint8_t out[32]) {
    uint64_t bits = c->bits;
    uint8_t pad = 0x80;
    sha256_update(c, &pad, 1);
    uint8_t zero = 0;
    while (c->used != 56) sha256_update(c, &zero, 1);
    uint8_t len_be[8];
    for (int i = 0; i < 8; ++i) len_be[i] = (uint8_t)(bits >> (56 - i * 8));
    sha256_update(c, len_be, 8);
    for (int i = 0; i < 8; ++i) {
        out[i * 4]     = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(c->h[i]);
    }
}

/* ------------------------------------------------------------------ */
/* ChaCha20                                                            */
/* ------------------------------------------------------------------ */
static inline uint32_t rotl32(uint32_t x, unsigned n) { return (x << n) | (x >> (32 - n)); }

static uint32_t load_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store_le32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t g_chacha_key[8];
static uint32_t g_chacha_nonce[3];
static uint64_t g_chacha_counter;
static spinlock_t g_random_lock = SPINLOCK_INIT;
static int g_random_ready = 0;
static int g_has_hardware = 0;
static int g_has_rdseed = 0;

static void chacha20_block(const uint32_t key[8], const uint32_t nonce[3],
                           uint64_t counter, uint8_t out[64]) {
    uint32_t st[16];
    st[0] = 0x61707865u; st[1] = 0x3320646eu; st[2] = 0x79622d32u; st[3] = 0x6b206574u;
    for (int i = 0; i < 8; ++i) st[4 + i] = key[i];
    st[12] = (uint32_t)(counter & 0xffffffffu);
    st[13] = (uint32_t)(counter >> 32);
    st[14] = nonce[0]; st[15] = nonce[1];
    uint32_t x[16];
    memcpy(x, st, sizeof(x));
    for (int i = 0; i < 10; ++i) {
        #define QR(a,b,c,d) do { \
            a += b; d ^= a; d = rotl32(d, 16); \
            c += d; b ^= c; b = rotl32(b, 12); \
            a += b; d ^= a; d = rotl32(d, 8); \
            c += d; b ^= c; b = rotl32(b, 7); \
        } while (0)
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
        #undef QR
    }
    for (int i = 0; i < 16; ++i) store_le32(out + i * 4, x[i] + st[i]);
    /* nonce[2] is unused by the 96-bit-nonce block; fold it in for expansion */
    (void)nonce[2];
}

static int cpu_has_rdrand(void) {
    /* Cached from cpu_detect_and_verify() (CPUID.01H:ECX[30]). */
    return g_cpu_info.has_rdrand ? 1 : 0;
}

static int cpu_has_rdseed(void) {
    /* Cached from cpu_detect_and_verify() (CPUID.07H:EBX[18]). */
    return g_cpu_info.has_rdseed ? 1 : 0;
}

static int cpu_has_rdtscp(void) {
    /* Cached from cpu_detect_and_verify() (CPUID.80000001H:EDX[27]).
     * Core 2 (Yorkfield/Kentsfield) lacks RDTSCP; executing it raises #UD. */
    return g_cpu_info.has_rdtscp ? 1 : 0;
}

static int rdrand64(uint64_t* out) {
    uint64_t v = 0;
    unsigned char ok = 0;
    for (int i = 0; i < 8; ++i) {
        __asm__ volatile ("rdrand %0; setc %1" : "=r"(v), "=qm"(ok) :: "cc");
        if (ok) { *out = v; return 1; }
    }
    return 0;
}

static int rdseed64(uint64_t* out) {
    uint64_t v = 0;
    unsigned char ok = 0;
    for (int i = 0; i < 16; ++i) {
        __asm__ volatile ("rdseed %0; setc %1" : "=r"(v), "=qm"(ok) :: "cc");
        if (ok) { *out = v; return 1; }
    }
    return 0;
}

static inline uint64_t read_tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t read_tscp(void) {
    if (cpu_has_rdtscp()) {
        uint32_t lo, hi, aux;
        __asm__ volatile ("rdtscp" : "=a"(lo), "=d"(hi), "=c"(aux) :: "memory");
        return ((uint64_t)hi << 32) | lo;
    }
    /* Serialised RDTSC fallback for CPUs without RDTSCP (Core 2 et al). */
    uint32_t lo, hi;
    __asm__ volatile ("lfence" ::: "memory");
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi) :: "memory");
    return ((uint64_t)hi << 32) | lo;
}

static void hash_key(const void* extra, size_t len) {
    sha256_ctx_t c;
    uint8_t digest[32];
    sha256_init(&c);
    sha256_update(&c, g_chacha_key, sizeof(g_chacha_key));
    sha256_update(&c, g_chacha_nonce, sizeof(g_chacha_nonce));
    uint64_t ts = read_tscp();
    sha256_update(&c, &ts, sizeof(ts));
    if (extra && len) sha256_update(&c, extra, len);
    sha256_final(&c, digest);
    memcpy(g_chacha_key, digest, sizeof(g_chacha_key));
    /* derive next nonce from the second half of a second hash */
    sha256_init(&c);
    sha256_update(&c, digest, sizeof(digest));
    sha256_update(&c, &ts, sizeof(ts));
    if (extra && len) sha256_update(&c, extra, len);
    sha256_final(&c, digest);
    memcpy(g_chacha_nonce, digest, sizeof(g_chacha_nonce));
}

void random_add_entropy(const void* data, size_t len) {
    if (!g_random_ready) return;
    uint64_t flags = spin_lock_irqsave(&g_random_lock);
    hash_key(data, len);
    spin_unlock_irqrestore(&g_random_lock, flags);
}

void random_init(void) {
    sha256_ctx_t c;
    uint8_t seed[32];
    uint64_t words[32];
    size_t count = 0;

    memset(words, 0, sizeof(words));
    words[count++] = read_tsc();
    words[count++] = read_tscp();
    uint32_t eax, ebx, ecx, edx;
    cpuid(0, 0, &eax, &ebx, &ecx, &edx);
    words[count++] = ((uint64_t)ebx << 32) | edx ^ ((uint64_t)ecx << 16);
    cpuid(1, 0, &eax, &ebx, &ecx, &edx);
    words[count++] = ((uint64_t)eax << 32) | ((uint64_t)ecx ^ edx);
    words[count++] = cpu_monotonic_ns();
    words[count++] = (uint64_t)(uintptr_t)&g_random_lock;
    words[count++] = read_tsc();
    words[count++] = read_tscp();
    if (cpu_has_rdrand()) {
        g_has_hardware = 1;
        for (int i = 0; i < 4; ++i) {
            uint64_t v;
            if (rdrand64(&v)) words[count++] = v;
        }
    }
    if (cpu_has_rdseed()) {
        g_has_hardware = 1;
        g_has_rdseed = 1;
        for (int i = 0; i < 4; ++i) {
            uint64_t v;
            if (rdseed64(&v)) words[count++] = v;
        }
    }
    /* A few TSC-jitter samples */
    for (int i = 0; i < 8; ++i) {
        uint64_t a = read_tsc();
        for (volatile int spin = 0; spin < 64; ++spin) { }
        uint64_t b = read_tsc();
        words[count++] = a ^ (b << 1);
    }
    if (count > 32) count = 32;
    sha256_init(&c);
    sha256_update(&c, words, count * sizeof(words[0]));
    sha256_final(&c, seed);
    memcpy(g_chacha_key, seed, sizeof(g_chacha_key));
    memcpy(g_chacha_nonce, seed + 24, sizeof(g_chacha_nonce));
    g_chacha_counter = ((uint64_t)seed[0] << 56) | ((uint64_t)seed[1] << 48) |
                       ((uint64_t)seed[2] << 40) | seed[3];
    g_random_ready = 1;
    /* Wipe the seed material from the stack. */
    memset(seed, 0, sizeof(seed));
    memset(words, 0, sizeof(words));
}

int random_has_hardware_source(void) { return g_has_hardware; }

static void random_fill_locked(uint8_t* out, size_t len) {
    uint8_t block[64];
    while (len) {
        /* Only re-seed from RDSEED when the CPU actually implements it;
         * RDRAND-only CPUs (e.g. Ivy Bridge) would #UD on RDSEED. */
        if (g_has_rdseed) {
            uint64_t v;
            if (rdseed64(&v)) {
                uint8_t ent[8];
                for (int i = 0; i < 8; ++i) ent[i] = (uint8_t)(v >> (i * 8));
                hash_key(ent, sizeof(ent));
            }
        }
        chacha20_block(g_chacha_key, g_chacha_nonce, g_chacha_counter++, block);
        size_t n = len < 64 ? len : 64;
        memcpy(out, block, n);
        out += n;
        len -= n;
        /* Forward secrecy: rekey with the emitted block mixed into SHA-256. */
        sha256_ctx_t c;
        uint8_t digest[32];
        sha256_init(&c);
        sha256_update(&c, g_chacha_key, sizeof(g_chacha_key));
        sha256_update(&c, block, sizeof(block));
        sha256_update(&c, g_chacha_nonce, sizeof(g_chacha_nonce));
        sha256_final(&c, digest);
        memcpy(g_chacha_key, digest, sizeof(g_chacha_key));
        memcpy(g_chacha_nonce, digest + 20, sizeof(g_chacha_nonce));
    }
    memset(block, 0, sizeof(block));
}

void random_bytes(void* out, size_t len) {
    if (!out || !len) return;
    if (!g_random_ready) random_init();
    uint64_t flags = spin_lock_irqsave(&g_random_lock);
    uint64_t ts = read_tsc();
    /* Always stir in fresh timing jitter. */
    uint8_t jitter[8];
    for (int i = 0; i < 8; ++i) jitter[i] = (uint8_t)(ts >> (i * 8));
    hash_key(jitter, sizeof(jitter));
    random_fill_locked((uint8_t*)out, len);
    spin_unlock_irqrestore(&g_random_lock, flags);
}

uint32_t random_u32(void) {
    uint32_t v = 0;
    random_bytes(&v, sizeof(v));
    return v;
}

uint64_t random_u64(void) {
    uint64_t v = 0;
    random_bytes(&v, sizeof(v));
    return v;
}
