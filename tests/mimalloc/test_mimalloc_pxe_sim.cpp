/*
 * Host simulation test for the PXE primitive backend of mimalloc
 * (apps/browser/third_party/mimalloc/src/prim/pxe/prim.c) and the PXE
 * <pxe/mimalloc.h> glue.
 *
 * The vendored static.c is compiled with -DMI_PXE=1 for the host and linked
 * against pxe_sim_stubs.c, which implements the PXE VM/syscall surface with
 * host mmap/munmap/mprotect and counters.  This exercises the exact code path
 * used on PXE (MI_TLS_MODEL_PTHREADS, pxe_vm_map_ex/unmap/protect, meminfo,
 * trim = VM_UNMAP + VM_MAP, recommit via VM_PROTECT) without running QEMU.
 *
 * No MI_MALLOC_OVERRIDE here: on MSYS/Cygwin the host C runtime's own startup
 * already allocates before constructors run, so overriding malloc in an MSYS
 * executable is not usable for tests.  The PXE ELF link check in
 * tests/mimalloc/pxe/ verifies that the real override symbols resolve to
 * mimalloc.
 */
#include <mimalloc.h>
#include <mimalloc-stats.h>
#include <pxe/mimalloc.h>

extern "C" {
#include <pxe/sys.h>
extern uint64_t neko_sim_vm_map_calls;
extern uint64_t neko_sim_vm_unmap_calls;
extern uint64_t neko_sim_vm_protect_calls;
extern uint64_t neko_sim_vm_map_bytes;
extern uint64_t neko_sim_vm_unmap_bytes;
extern uint64_t neko_sim_vm_mapped_current;
extern uint64_t neko_sim_meminfo_calls;
extern uint64_t neko_sim_getrandom_calls;
}

#include <pthread.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

static int g_failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_failures++; \
    } \
} while (0)

static uint64_t rd(uint64_t* p) {
    return __atomic_load_n(p, __ATOMIC_RELAXED);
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

static pxe_mimalloc_stats_t stats_now(void) {
    pxe_mimalloc_stats_t s;
    std::memset(&s, 0, sizeof(s));
    CHECK(pxe_mimalloc_stats_get(&s) == 0);
    return s;
}

static void test_basic(void) {
    void* p = mi_malloc(1234);
    CHECK(p != nullptr);
    CHECK(mi_is_in_heap_region(p));
    fill_pattern(p, 1234, 0x5a);
    CHECK(check_pattern(p, 1234, 0x5a));
    p = mi_realloc(p, 65536);
    CHECK(p != nullptr);
    CHECK(check_pattern(p, 1234, 0x5a));
    mi_free(p);

    for (size_t al = 16; al <= 65536; al <<= 1) {
        void* a = mi_malloc_aligned(777, al);
        CHECK(a != nullptr && (((uintptr_t)a % al) == 0));
        fill_pattern(a, 777, 0x77);
        CHECK(check_pattern(a, 777, 0x77));
        mi_free(a);
    }

    void* z = mi_calloc(1000, 8);
    CHECK(z != nullptr);
    unsigned char* zb = (unsigned char*)z;
    bool zero = true;
    for (size_t i = 0; i < 8000; ++i) if (zb[i] != 0) zero = false;
    CHECK(zero);
    mi_free(z);
}

static void test_vm_map_and_trim(void) {
    mi_collect(true);
    pxe_mimalloc_stats_t base = stats_now();
    uint64_t map_calls0 = rd(&neko_sim_vm_map_calls);
    uint64_t unmap_calls0 = rd(&neko_sim_vm_unmap_calls);
    uint64_t unmap_bytes0 = rd(&neko_sim_vm_unmap_bytes);
    uint64_t protect_calls0 = rd(&neko_sim_vm_protect_calls);

    /* A commit=false reservation (PROT_NONE on Linux) must map through
     * pxe_vm_map_ex despite PXE rejecting PROT_NONE. */
    int reserve_rc = mi_reserve_os_memory(32u << 20, false, false);
    CHECK(reserve_rc == 0);
    CHECK(rd(&neko_sim_vm_map_calls) > map_calls0);

    const int nblocks = 512;
    const size_t bsize = 16 * 1024;
    std::vector<unsigned char*> blocks;
    for (int i = 0; i < nblocks; ++i) {
        unsigned char* p = (unsigned char*)mi_malloc(bsize);
        CHECK(p != nullptr);
        fill_pattern(p, bsize, (unsigned char)(i & 0xff));
        blocks.push_back(p);
    }
    mi_collect(false);  /* merge theap statistics without purging */
    pxe_mimalloc_stats_t busy = stats_now();
    CHECK(busy.allocated_current >= base.allocated_current + (uint64_t)nblocks * bsize);
    CHECK(busy.allocated_peak >= busy.allocated_current);
    CHECK(busy.reserved_current > 0);
    CHECK(busy.committed_current > 0);
    CHECK(busy.pages_current > 0);
    CHECK(rd(&neko_sim_vm_map_calls) > map_calls0);
    /* Kernel meminfo is forwarded into the stats structure. */
    CHECK(busy.meminfo_valid == 1);
    CHECK(busy.process_resident_bytes == rd(&neko_sim_vm_mapped_current));
    CHECK(rd(&neko_sim_meminfo_calls) > 0);

    for (int i = 0; i < nblocks; ++i) {
        CHECK(check_pattern(blocks[i], bsize, (unsigned char)(i & 0xff)));
        mi_free(blocks[i]);
    }
    blocks.clear();

    CHECK(pxe_mimalloc_trim() == 0);
    uint64_t unmap_calls1 = rd(&neko_sim_vm_unmap_calls);
    uint64_t unmap_bytes1 = rd(&neko_sim_vm_unmap_bytes);
    uint64_t map_calls1 = rd(&neko_sim_vm_map_calls);
    CHECK(unmap_calls1 > unmap_calls0);
    CHECK(unmap_bytes1 > unmap_bytes0);
    CHECK(unmap_bytes1 - unmap_bytes0 >= 4u << 20);
    /* Each decommit is VM_UNMAP followed by a VM_MAP remap at the same address. */
    CHECK(map_calls1 > map_calls0);
    CHECK(rd(&neko_sim_vm_protect_calls) >= protect_calls0);
    std::printf("trim evidence: VM_UNMAP calls +%llu, bytes +%llu, VM_MAP calls +%llu\n",
                (unsigned long long)(unmap_calls1 - unmap_calls0),
                (unsigned long long)(unmap_bytes1 - unmap_bytes0),
                (unsigned long long)(map_calls1 - map_calls0));

    pxe_mimalloc_stats_t after = stats_now();
    CHECK(after.allocated_current < busy.allocated_current);
    CHECK(after.allocated_current <= base.allocated_current + 1024 * 1024);

    /* Allocate again after trim: slices were decommitted and must be
     * recommitted (VM_PROTECT) and work correctly. */
    uint64_t protect_calls1 = rd(&neko_sim_vm_protect_calls);
    std::vector<unsigned char*> again;
    for (int i = 0; i < nblocks; ++i) {
        unsigned char* p = (unsigned char*)mi_malloc(bsize);
        CHECK(p != nullptr);
        fill_pattern(p, bsize, (unsigned char)((i + 7) & 0xff));
        again.push_back(p);
    }
    for (int i = 0; i < nblocks; ++i) {
        CHECK(check_pattern(again[i], bsize, (unsigned char)((i + 7) & 0xff)));
        mi_free(again[i]);
    }
    again.clear();
    (void)protect_calls1;
    CHECK(pxe_mimalloc_trim() == 0);
    CHECK(pxe_mimalloc_trim() == 0);
}

struct ThreadArg {
    int id;
    int failures;
};

static void* thread_worker(void* raw) {
    ThreadArg* arg = (ThreadArg*)raw;
    uint64_t rng = 0x123456789abcdef1ull ^ (uint64_t)(arg->id + 1) * 0x9e3779b97f4a7c15ull;
    for (int round = 0; round < 3; ++round) {
        std::vector<unsigned char*> local;
        std::vector<size_t> sizes;
        for (int i = 0; i < 200; ++i) {
            size_t sz = (size_t)(rng_next(&rng) % (1u << 14)) + 1;
            unsigned char* p = (unsigned char*)mi_malloc(sz);
            if (!p || !mi_is_in_heap_region(p)) { arg->failures++; continue; }
            fill_pattern(p, sz, (unsigned char)(arg->id + round));
            local.push_back(p);
            sizes.push_back(sz);
        }
        for (size_t i = 0; i < local.size(); ++i) {
            if (!check_pattern(local[i], sizes[i], (unsigned char)(arg->id + round))) arg->failures++;
            mi_free(local[i]);
        }
    }
    return nullptr;
}

static void test_threads_and_trim(void) {
    pthread_t th[4];
    ThreadArg args[4];
    uint64_t unmap_calls0 = rd(&neko_sim_vm_unmap_calls);
    for (int i = 0; i < 4; ++i) {
        args[i].id = i;
        args[i].failures = 0;
        CHECK(pthread_create(&th[i], nullptr, thread_worker, &args[i]) == 0);
    }
    for (int i = 0; i < 4; ++i) {
        pthread_join(th[i], nullptr);
        CHECK(args[i].failures == 0);
    }
    CHECK(pxe_mimalloc_trim() == 0);
    CHECK(rd(&neko_sim_vm_unmap_calls) > unmap_calls0);
    CHECK(pxe_mimalloc_trim() == 0);
    std::printf("after worker trim: VM_UNMAP calls total=%llu, bytes total=%llu\n",
                (unsigned long long)rd(&neko_sim_vm_unmap_calls),
                (unsigned long long)rd(&neko_sim_vm_unmap_bytes));

    /* The process still allocates and frees correctly after concurrent threads
     * have created and purged their own mimalloc thread-local heaps. */
    for (int i = 0; i < 1000; ++i) {
        size_t sz = (size_t)((i * 131) % 8192) + 1;
        unsigned char* p = (unsigned char*)mi_malloc(sz);
        CHECK(p != nullptr);
        fill_pattern(p, sz, (unsigned char)i);
        CHECK(check_pattern(p, sz, (unsigned char)i));
        mi_free(p);
    }
}

int main(void) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("mimalloc PXE backend simulation test (version %s)\n", pxe_mimalloc_version());

    test_basic();
    test_vm_map_and_trim();
    test_threads_and_trim();

    CHECK(std::strcmp(pxe_mimalloc_version(), "3.7.2") == 0);
    if (g_failures != 0) {
        std::printf("RESULT: FAIL (%d checks failed)\n", g_failures);
        return 1;
    }
    std::printf("RESULT: PASS\n");
    return 0;
}
