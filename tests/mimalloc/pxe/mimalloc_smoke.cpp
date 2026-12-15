// PXE_RUNTIME=posix mimalloc smoke test (built and packaged; run under QEMU
// separately).  Exercises malloc/free/calloc/realloc/aligned_alloc/
// posix_memalign, C++ new/delete, STL containers, pthread workers and the
// <pxe/mimalloc.h> stats/trim API with mimalloc linked ahead of libpxec.a.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#include <malloc.h>
#include <mimalloc.h>
#include <pthread.h>
#include <pxe/mimalloc.h>

struct Base {
    virtual ~Base() = default;
    virtual int value() const { return 1; }
};
struct Derived : Base {
    int value() const override { return 42; }
};

static int g_failures = 0;

static void check(bool cond, const char* what) {
    if (!cond) {
        std::printf("CHECK FAILED: %s\n", what);
        g_failures++;
    }
}

static void* worker(void* raw) {
    int id = (int)(long)raw;
    for (int round = 0; round < 4; ++round) {
        std::vector<void*> blocks;
        for (int i = 0; i < 128; ++i) {
            size_t sz = (size_t)((i * 97 + id * 31 + round * 13) % 4096) + 16;
            unsigned char* p = (unsigned char*)std::malloc(sz);
            if (!p) { g_failures++; continue; }
            std::memset(p, id + round, sz);
            blocks.push_back(p);
        }
        for (void* p : blocks) std::free(p);
        std::string s(256, (char)('a' + id));
        s += s;
        check(s.size() == 512 && s[0] == (char)('a' + id), "std::string in thread");
        std::vector<int> v(512, id);
        std::reverse(v.begin(), v.end());
        check(v.front() == id && v.back() == id, "std::vector in thread");
        Derived* d = new Derived();
        check(d->value() == 42, "new/delete in thread");
        delete d;
    }
    return nullptr;
}

int main() {
    std::printf("mimalloc smoke: version=%s\n", pxe_mimalloc_version());
    check(std::strcmp(pxe_mimalloc_version(), "3.7.2") == 0, "version");

    // C allocator entry points.
    unsigned char* p = (unsigned char*)std::malloc(1000);
    check(p != nullptr, "malloc");
    if (p) {
        std::memset(p, 0x5a, 1000);
        check(mi_is_in_heap_region(p), "malloc served by mimalloc");
        p = (unsigned char*)std::realloc(p, 200000);
        check(p != nullptr, "realloc");
        check(p[0] == 0x5a && p[999] == 0x5a, "realloc preserves data");
        std::free(p);
    }
    unsigned char* z = (unsigned char*)std::calloc(256, 16);
    check(z != nullptr, "calloc");
    if (z) {
        bool zero = true;
        for (int i = 0; i < 256 * 16; ++i) if (z[i] != 0) zero = false;
        check(zero, "calloc zeroed");
        std::free(z);
    }
    void* a = nullptr;
    check(posix_memalign(&a, 4096, 8192) == 0, "posix_memalign");
    check(a != nullptr && (((uintptr_t)a % 4096) == 0), "posix_memalign aligned");
    if (a) std::free(a);
    void* aa = aligned_alloc(256, 1024);
    check(aa != nullptr && (((uintptr_t)aa % 256) == 0), "aligned_alloc");
    if (aa) std::free(aa);
    void* mp = nullptr;
    size_t usable = 0;
    void* probe = std::malloc(123);
    if (probe) {
        check(malloc_usable_size(probe) >= 123, "malloc_usable_size");
        std::free(probe);
    }
    (void)mp; (void)usable;

    // C++ new/delete (libc++abi's weak operators resolve to mimalloc's strong ones).
    Base* b = new Derived();
    check(b->value() == 42, "new Derived");
    delete b;
    int* arr = new int[1024];
    for (int i = 0; i < 1024; ++i) arr[i] = i;
    check(arr[1023] == 1023, "new[]");
    delete[] arr;

    // STL containers allocate through operator new -> mimalloc.
    std::vector<std::string> words;
    for (int i = 0; i < 500; ++i) words.push_back("neko-browser-" + std::to_string(i));
    std::unordered_map<std::string, int> index;
    for (int i = 0; i < 500; ++i) index[words[(size_t)i]] = i;
    check(index.size() == 500 && index["neko-browser-499"] == 499, "STL containers");
    words.clear();
    index.clear();

    // Large blocks (arena purge / decommit path).
    std::vector<unsigned char*> big;
    for (int i = 0; i < 64; ++i) {
        unsigned char* q = (unsigned char*)std::malloc(65536);
        check(q != nullptr, "large malloc");
        if (q) {
            std::memset(q, i, 65536);
            big.push_back(q);
        }
    }
    for (unsigned char* q : big) std::free(q);
    big.clear();

    pxe_mimalloc_stats_t stats;
    std::memset(&stats, 0, sizeof(stats));
    check(pxe_mimalloc_stats_get(&stats) == 0, "stats_get");
    std::printf("stats: allocated=%llu peak=%llu reserved=%llu committed=%llu resident=%llu free=%llu/%llu meminfo=%u\n",
                (unsigned long long)stats.allocated_current,
                (unsigned long long)stats.allocated_peak,
                (unsigned long long)stats.reserved_current,
                (unsigned long long)stats.committed_current,
                (unsigned long long)stats.process_resident_bytes,
                (unsigned long long)stats.system_free_bytes,
                (unsigned long long)stats.system_total_bytes,
                (unsigned)stats.meminfo_valid);
    check(stats.meminfo_valid == 1, "kernel meminfo available");
    check(stats.page_size == 4096, "page size");
    check(stats.allocated_peak >= 200000, "peak tracking");

    // pthread workers (mimalloc per-thread heaps + cross-thread free safety).
    pthread_t th[4];
    for (int i = 0; i < 4; ++i) {
        check(pthread_create(&th[i], nullptr, worker, (void*)(long)i) == 0, "pthread_create");
    }
    for (int i = 0; i < 4; ++i) pthread_join(th[i], nullptr);

    check(pxe_mimalloc_trim() == 0, "trim");
    std::memset(&stats, 0, sizeof(stats));
    check(pxe_mimalloc_stats_get(&stats) == 0, "stats_get after trim");
    std::printf("after trim: allocated=%llu peak=%llu resident=%llu free=%llu/%llu\n",
                (unsigned long long)stats.allocated_current,
                (unsigned long long)stats.allocated_peak,
                (unsigned long long)stats.process_resident_bytes,
                (unsigned long long)stats.system_free_bytes,
                (unsigned long long)stats.system_total_bytes);

    // Allocations must keep working after the trim/decommit cycle.
    void* after = std::malloc(1 << 20);
    check(after != nullptr, "malloc after trim");
    if (after) std::free(after);

    std::printf("RESULT: %s (%d failures)\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
