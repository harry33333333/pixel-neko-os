/*
 * Host test for the vendored mimalloc 3.7.2 (PXE target sources) and the
 * <pxe/mimalloc.h> statistics/trim glue.
 *
 * Built WITHOUT MI_MALLOC_OVERRIDE because this test runs on the MSYS/Cygwin
 * host, where mimalloc deliberately does not override the Cygwin DLL's
 * allocator; the PXE ELF link itself is checked by tests/mimalloc/pxe.  All
 * mimalloc API entry points used by the PXE overrides (malloc/calloc/realloc/
 * aligned_alloc/posix_memalign/new) are exercised directly, together with
 * pxe_mimalloc_stats_get() / pxe_mimalloc_trim() and the mock kernel meminfo
 * query.
 */
#include <mimalloc.h>
#include <pxe/mimalloc.h>

extern "C" {
#include <pxe/sys.h>
}

#include <pthread.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static int g_failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_failures++; \
    } \
} while (0)

static std::atomic<uint64_t> g_mock_resident{0};

extern "C" int pxe_sys_query_meminfo(pxe_meminfo_t* out) {
    if (!out) return -1;
    out->total_bytes = 4ull * 1024 * 1024 * 1024;
    out->free_bytes = 3ull * 1024 * 1024 * 1024;
    out->used_bytes = 1ull * 1024 * 1024 * 1024;
    out->process_used_bytes = g_mock_resident.load(std::memory_order_relaxed);
    out->page_size = 4096;
    out->reserved = 0;
    return 0;
}

static uint64_t rng_next(uint64_t* state) {
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

static void fill_pattern(void* p, size_t n, unsigned char seed) {
    unsigned char* b = (unsigned char*)p;
    for (size_t i = 0; i < n; ++i) b[i] = (unsigned char)(seed + i * 31u);
}

static bool check_pattern(const void* p, size_t n, unsigned char seed) {
    const unsigned char* b = (const unsigned char*)p;
    for (size_t i = 0; i < n; ++i) {
        if (b[i] != (unsigned char)(seed + i * 31u)) return false;
    }
    return true;
}

struct Slot {
    unsigned char* p;
    size_t n;
    unsigned char tag;
};

static void test_basic(void) {
    void* p = mi_malloc(123);
    CHECK(p != nullptr);
    CHECK(mi_is_in_heap_region(p));
    fill_pattern(p, 123, 0x11);
    CHECK(check_pattern(p, 123, 0x11));
    mi_free(p);
    mi_free(nullptr);

    unsigned char* z = (unsigned char*)mi_calloc(256, 8);
    CHECK(z != nullptr);
    bool all_zero = true;
    for (size_t i = 0; i < 256 * 8; ++i) if (z[i] != 0) all_zero = false;
    CHECK(all_zero);
    mi_free(z);

    unsigned char* z2 = (unsigned char*)mi_zalloc(1000);
    CHECK(z2 != nullptr);
    all_zero = true;
    for (size_t i = 0; i < 1000; ++i) if (z2[i] != 0) all_zero = false;
    CHECK(all_zero);
    mi_free(z2);

    /* 0-byte allocations must be safe to free. */
    void* zero = mi_malloc(0);
    mi_free(zero);
}

static void test_realloc(void) {
    unsigned char* p = (unsigned char*)mi_malloc(64);
    CHECK(p != nullptr);
    fill_pattern(p, 64, 0x22);
    CHECK(mi_usable_size(p) >= 64);
    CHECK(mi_malloc_size(p) >= 64);

    p = (unsigned char*)mi_realloc(p, 4096);
    CHECK(p != nullptr);
    CHECK(check_pattern(p, 64, 0x22));
    fill_pattern(p + 64, 4096 - 64, 0x33);

    p = (unsigned char*)mi_realloc(p, 32);
    CHECK(p != nullptr);
    CHECK(check_pattern(p, 32, 0x22));

    p = (unsigned char*)mi_realloc(p, 1 << 20);
    CHECK(p != nullptr);
    CHECK(check_pattern(p, 32, 0x22));
    mi_free(p);

    /* realloc(NULL, n) == malloc(n).  mimalloc returns a non-NULL zero-size
     * allocation for realloc(p, 0) (rather than NULL as glibc does), so just
     * make sure it is safe to free. */
    void* q = mi_realloc(nullptr, 128);
    CHECK(q != nullptr);
    void* r = mi_realloc(q, 0);
    mi_free(r);
}

static void test_aligned(void) {
    static const size_t aligns[] = { 16, 32, 64, 128, 256, 4096, 65536 };
    static const size_t sizes[] = { 1, 17, 1000, 100000 };
    for (size_t ai = 0; ai < sizeof(aligns) / sizeof(aligns[0]); ++ai) {
        for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); ++si) {
            size_t al = aligns[ai];
            size_t sz = sizes[si];
            void* p = mi_malloc_aligned(sz, al);
            CHECK(p != nullptr);
            CHECK(((uintptr_t)p % al) == 0);
            CHECK(mi_usable_size(p) >= sz);
            fill_pattern(p, sz, (unsigned char)(ai * 7 + si));
            CHECK(check_pattern(p, sz, (unsigned char)(ai * 7 + si)));
            CHECK(mi_is_in_heap_region(p));
            mi_free(p);
        }
    }

    for (size_t al = 16; al <= 4096; al <<= 1) {
        void* p = nullptr;
        CHECK(mi_posix_memalign(&p, al, 333) == 0);
        CHECK(p != nullptr && ((uintptr_t)p % al) == 0);
        mi_free(p);

        p = mi_aligned_alloc(al, 333);
        CHECK(p != nullptr && ((uintptr_t)p % al) == 0);
        mi_free(p);

        p = mi_memalign(al, 333);
        CHECK(p != nullptr && ((uintptr_t)p % al) == 0);
        mi_free(p);
    }

    void* bad = nullptr;
    CHECK(mi_posix_memalign(&bad, 3, 100) != 0);

    void* at = mi_malloc_aligned_at(1000, 64, 16);
    CHECK(at != nullptr);
    mi_free(at);

    void* v = mi_valloc(100);
    CHECK(v != nullptr && (((uintptr_t)v % 4096) == 0));
    mi_free(v);
    void* pv = mi_pvalloc(100);
    CHECK(pv != nullptr && (((uintptr_t)pv % 4096) == 0));
    mi_free(pv);

    /* The C++ new/delete entry points in the PXE build forward to these. */
    void* n = mi_new(128);
    CHECK(n != nullptr);
    mi_free(n);
    void* na = mi_new_aligned(128, 64);
    CHECK(na != nullptr && (((uintptr_t)na % 64) == 0));
    mi_free(na);
    void* nn = mi_new_nothrow(1 << 20);
    CHECK(nn != nullptr);
    mi_free(nn);
}

static void test_large_and_sizeclasses(void) {
    static const size_t sizes[] = { 1, 2, 7, 8, 15, 16, 31, 32, 63, 64, 100, 255, 256,
                                    511, 512, 1000, 4095, 4096, 8191, 8192, 16384, 32768,
                                    65536, 100000, 262144, 1 << 20, 4 << 20 };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        size_t sz = sizes[i];
        unsigned char* p = (unsigned char*)mi_malloc(sz);
        CHECK(p != nullptr);
        CHECK(mi_is_in_heap_region(p));
        p[0] = (unsigned char)i;
        CHECK(p[0] == (unsigned char)i);
        if (sz > 1) {
            p[sz - 1] = (unsigned char)(i ^ 0x5a);
            CHECK(p[sz - 1] == (unsigned char)(i ^ 0x5a));
        }
        CHECK(mi_usable_size(p) >= sz);
        mi_free(p);
    }

    /* Large blocks are served via OS allocations / large arena slices. */
    size_t big = 16u << 20;
    unsigned char* b = (unsigned char*)mi_malloc(big);
    CHECK(b != nullptr);
    for (size_t off = 0; off < big; off += 4096) b[off] = (unsigned char)(off >> 12);
    for (size_t off = 0; off < big; off += 4096) CHECK(b[off] == (unsigned char)(off >> 12));
    mi_free(b);
}

static void test_stress(void) {
    std::vector<Slot> slots(512, Slot{nullptr, 0, 0});
    uint64_t rng = 0x9E3779B97F4A7C15ull;
    const int iterations = 60000;
    for (int it = 0; it < iterations; ++it) {
        size_t idx = (size_t)(rng_next(&rng) % slots.size());
        Slot& s = slots[idx];
        if (s.p != nullptr) {
            CHECK(check_pattern(s.p, s.n, s.tag));
            if ((rng_next(&rng) & 7u) == 0 && s.n < (1u << 20)) {
                size_t newn = (size_t)(rng_next(&rng) % (1u << 21)) + 1;
                unsigned char* np = (unsigned char*)mi_realloc(s.p, newn);
                CHECK(np != nullptr);
                size_t keep = s.n < newn ? s.n : newn;
                CHECK(check_pattern(np, keep, s.tag));
                s.p = np;
                s.n = newn;
                fill_pattern(np, newn, s.tag);
            } else {
                mi_free(s.p);
                s.p = nullptr;
                s.n = 0;
            }
        } else {
            size_t sz;
            uint64_t r = rng_next(&rng);
            if ((r & 63u) == 0) sz = (size_t)(r % (1u << 20)) + 1;
            else sz = (size_t)(r % 8192) + 1;
            unsigned char tag = (unsigned char)(r >> 8);
            s.p = (unsigned char*)mi_malloc(sz);
            CHECK(s.p != nullptr);
            s.n = sz;
            s.tag = tag;
            fill_pattern(s.p, sz, tag);
        }
    }
    for (Slot& s : slots) if (s.p != nullptr) mi_free(s.p);
}

static pthread_mutex_t g_free_mutex = PTHREAD_MUTEX_INITIALIZER;

struct FreeArg {
    int id;
    std::vector<void*>* queue;
};

static void* free_worker(void* raw) {
    FreeArg* arg = (FreeArg*)raw;
    for (;;) {
        pthread_mutex_lock(&g_free_mutex);
        void* p = nullptr;
        if (!arg->queue->empty()) {
            p = arg->queue->back();
            arg->queue->pop_back();
        }
        pthread_mutex_unlock(&g_free_mutex);
        if (!p) break;
        mi_free(p);
    }
    return nullptr;
}

static void* own_worker(void* raw) {
    int id = *(int*)raw;
    uint64_t rng = 0x51ed270b + (uint64_t)id * 7919;
    for (int round = 0; round < 4; ++round) {
        std::vector<Slot> local;
        for (int i = 0; i < 250; ++i) {
            size_t sz = (size_t)(rng_next(&rng) % (1u << 14)) + 1;
            unsigned char* p = (unsigned char*)mi_malloc(sz);
            if (!p) { g_failures++; continue; }
            fill_pattern(p, sz, (unsigned char)(id + round));
            local.push_back(Slot{p, sz, (unsigned char)(id + round)});
        }
        for (Slot& s : local) {
            if (!check_pattern(s.p, s.n, s.tag)) g_failures++;
            mi_free(s.p);
        }
    }
    return nullptr;
}

static void test_threads(void) {
    /* Each worker does allocate/fill/check/free on its own; the main thread
     * allocates a batch and other threads free it concurrently. */
    pthread_t th[4];
    FreeArg fargs[4];
    std::vector<void*> queue;
    for (int i = 0; i < 4000; ++i) {
        size_t sz = (size_t)((i * 37) % 4096) + 16;
        void* p = mi_malloc(sz);
        CHECK(p != nullptr);
        if (p) queue.push_back(p);
    }
    for (int i = 0; i < 4; ++i) {
        fargs[i].id = i;
        fargs[i].queue = &queue;
        CHECK(pthread_create(&th[i], nullptr, free_worker, &fargs[i]) == 0);
    }
    for (int i = 0; i < 4; ++i) pthread_join(th[i], nullptr);
    CHECK(queue.empty());

    int oargs[4] = { 0, 1, 2, 3 };
    for (int i = 0; i < 4; ++i) CHECK(pthread_create(&th[i], nullptr, own_worker, &oargs[i]) == 0);
    for (int i = 0; i < 4; ++i) pthread_join(th[i], nullptr);
}

static pxe_mimalloc_stats_t stats_now(void) {
    pxe_mimalloc_stats_t s;
    std::memset(&s, 0, sizeof(s));
    int rc = pxe_mimalloc_stats_get(&s);
    CHECK(rc == 0);
    return s;
}

static void test_stats_and_trim(void) {
    mi_collect(true);
    pxe_mimalloc_stats_t base = stats_now();
    CHECK(base.meminfo_valid == 1);
    CHECK(base.page_size == 4096);
    CHECK(base.system_total_bytes == 4ull * 1024 * 1024 * 1024);
    CHECK(base.system_free_bytes == 3ull * 1024 * 1024 * 1024);
    CHECK(base.system_used_bytes == 1ull * 1024 * 1024 * 1024);

    g_mock_resident.store(0x12345000ull);
    pxe_mimalloc_stats_t s = stats_now();
    CHECK(s.process_resident_bytes == 0x12345000ull);
    CHECK(pxe_mimalloc_resident() == 0x12345000ull);

    const size_t nblocks = 128;
    const size_t bsize = 64 * 1024;
    std::vector<void*> blocks;
    for (size_t i = 0; i < nblocks; ++i) {
        void* p = mi_malloc(bsize);
        CHECK(p != nullptr);
        std::memset(p, (int)(i & 0xff), bsize);
        blocks.push_back(p);
    }
    mi_collect(false);  /* merge theap statistics without purging */
    pxe_mimalloc_stats_t busy = stats_now();
    CHECK(busy.allocated_current >= base.allocated_current + (uint64_t)nblocks * bsize);
    CHECK(busy.allocated_peak >= busy.allocated_current);
    CHECK(busy.allocated_total >= busy.allocated_current);
    CHECK(busy.reserved_current > 0);
    CHECK(busy.pages_current > 0);
    CHECK(pxe_mimalloc_allocated() == busy.allocated_current);
    CHECK(pxe_mimalloc_peak() >= busy.allocated_peak);

    for (void* p : blocks) mi_free(p);
    blocks.clear();
    CHECK(pxe_mimalloc_trim() == 0);
    pxe_mimalloc_stats_t after = stats_now();
    CHECK(after.allocated_current < busy.allocated_current);
    CHECK(after.allocated_current <= base.allocated_current + 512 * 1024);
    CHECK(after.allocated_peak >= busy.allocated_peak);

    /* Trim must not break subsequent allocations. */
    for (size_t i = 0; i < 64; ++i) {
        unsigned char* p = (unsigned char*)mi_malloc(4096);
        CHECK(p != nullptr);
        fill_pattern(p, 4096, (unsigned char)i);
        CHECK(check_pattern(p, 4096, (unsigned char)i));
        mi_free(p);
    }
    CHECK(std::strcmp(pxe_mimalloc_version(), "3.7.2") == 0);
    CHECK(pxe_mimalloc_trim() == 0);
    CHECK(mi_version() >= 30702);
}

int main(void) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("mimalloc api host test (version %s, mi_version=%d)\n",
                pxe_mimalloc_version(), mi_version());

    test_basic();
    test_realloc();
    test_aligned();
    test_large_and_sizeclasses();
    test_stress();
    test_threads();
    test_stats_and_trim();

    if (g_failures != 0) {
        std::printf("RESULT: FAIL (%d checks failed)\n", g_failures);
        return 1;
    }
    std::printf("RESULT: PASS\n");
    return 0;
}
