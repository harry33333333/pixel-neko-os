/*
 * Host test stubs that emulate the PXE Ring 3 memory/syscall surface used by
 * mimalloc's PXE primitive backend (apps/browser/third_party/mimalloc/src/prim/pxe/prim.c).
 *
 * This lets the host test exercise the real PXE backend on MSYS/Cygwin:
 *   VM_MAP / VM_UNMAP / VM_PROTECT -> host mmap / munmap / mprotect
 *   SYS_QUERY(MEMINFO)             -> mock counters (process_used_bytes is the
 *                                     currently mapped byte count)
 *   GETRANDOM / TIME / sleep       -> host equivalents
 * Counters below are inspected by test_mimalloc_pxe_sim.cpp to verify that
 * pxe_mimalloc_trim() actually reaches VM_UNMAP and remaps the released range.
 */
#include <pxe/mem.h>
#include <pxe/sys.h>

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

uint64_t neko_sim_vm_map_calls = 0;
uint64_t neko_sim_vm_unmap_calls = 0;
uint64_t neko_sim_vm_protect_calls = 0;
uint64_t neko_sim_vm_map_bytes = 0;
uint64_t neko_sim_vm_unmap_bytes = 0;
uint64_t neko_sim_vm_mapped_current = 0;
uint64_t neko_sim_meminfo_calls = 0;
uint64_t neko_sim_getrandom_calls = 0;

#define NEKO_SIM_PAGE_SIZE 4096u

static void sim_add(uint64_t* counter, uint64_t value) {
    __atomic_add_fetch(counter, value, __ATOMIC_RELAXED);
}

static void* sim_map(void* hint, size_t length, int host_prot) {
    const int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    if (hint != NULL) {
        void* p = mmap(hint, length, host_prot, flags | MAP_FIXED, -1, 0);
        if (p != MAP_FAILED) return p;
    }
    return mmap(NULL, length, host_prot, flags, -1, 0);
}

static int sim_host_prot(uint32_t prot) {
    int p = 0;
    if (prot & PXE_PROT_READ) p |= PROT_READ;
    if (prot & PXE_PROT_WRITE) p |= PROT_WRITE;
    if (prot & PXE_PROT_EXEC) p |= PROT_EXEC;
    return p;
}

static size_t sim_round(size_t length) {
    return (length + NEKO_SIM_PAGE_SIZE - 1u) & ~(size_t)(NEKO_SIM_PAGE_SIZE - 1u);
}

static int sim_trace(void) {
    static int enabled = -1;
    if (enabled < 0) enabled = (getenv("NEKO_SIM_TRACE") != NULL);
    return enabled;
}

int pxe_vm_map_ex(void* hint, size_t length, uint32_t prot, void** out_addr) {
    sim_add(&neko_sim_vm_map_calls, 1);
    if (!out_addr || length == 0) return -22; /* -EINVAL */
    if (prot == 0) return -22;                /* PXE VM_MAP rejects PROT_NONE */
    if (prot & ~(uint32_t)(PXE_PROT_READ | PXE_PROT_WRITE | PXE_PROT_EXEC)) return -22;
    size_t len = sim_round(length);
    void* p = sim_map(hint, len, sim_host_prot(prot));
    if (p == MAP_FAILED) return -12;          /* -ENOMEM */
    if (sim_trace()) fprintf(stderr, "[sim] map hint=%p len=0x%zx prot=%u -> %p\n", hint, len, prot, p);
    *out_addr = p;
    sim_add(&neko_sim_vm_map_bytes, len);
    sim_add(&neko_sim_vm_mapped_current, len);
    return 0;
}

void* pxe_vm_map(void* hint, size_t length, uint32_t prot) {
    void* p = NULL;
    if (pxe_vm_map_ex(hint, length, prot, &p) != 0) return NULL;
    return p;
}

int pxe_vm_unmap(void* addr, size_t length) {
    sim_add(&neko_sim_vm_unmap_calls, 1);
    if (!addr || length == 0) return -22;
    size_t len = sim_round(length);
    if (munmap(addr, len) != 0) return -22;
    if (sim_trace()) fprintf(stderr, "[sim] unmap addr=%p len=0x%zx\n", addr, len);
    sim_add(&neko_sim_vm_unmap_bytes, len);
    uint64_t cur = __atomic_load_n(&neko_sim_vm_mapped_current, __ATOMIC_RELAXED);
    if (cur >= len) __atomic_sub_fetch(&neko_sim_vm_mapped_current, len, __ATOMIC_RELAXED);
    else __atomic_store_n(&neko_sim_vm_mapped_current, 0, __ATOMIC_RELAXED);
    return 0;
}

int pxe_vm_protect(void* addr, size_t length, uint32_t prot) {
    sim_add(&neko_sim_vm_protect_calls, 1);
    if (!addr || length == 0) return -22;
    size_t len = sim_round(length);
    int rc = mprotect(addr, len, sim_host_prot(prot));
    if (sim_trace()) fprintf(stderr, "[sim] protect addr=%p len=0x%zx prot=%u -> rc=%d errno=%d\n", addr, len, prot, rc, errno);
    if (rc != 0) return -22;
    return 0;
}

int pxe_sys_query_meminfo(pxe_meminfo_t* out) {
    sim_add(&neko_sim_meminfo_calls, 1);
    if (!out) return -22;
    const uint64_t total = 4ull * 1024 * 1024 * 1024;
    uint64_t used = __atomic_load_n(&neko_sim_vm_mapped_current, __ATOMIC_RELAXED);
    if (used > total / 2) used = total / 2;
    memset(out, 0, sizeof(*out));
    out->total_bytes = total;
    out->used_bytes = used;
    out->free_bytes = total - used;
    out->process_used_bytes = used;
    out->page_size = NEKO_SIM_PAGE_SIZE;
    return 0;
}

int pxe_getrandom(void* buf, size_t len) {
    sim_add(&neko_sim_getrandom_calls, 1);
    if (!buf && len) return -22;
    static uint64_t state = 0x9e3779b97f4a7c15ull;
    unsigned char* b = (unsigned char*)buf;
    for (size_t i = 0; i < len; ++i) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        b[i] = (unsigned char)(state >> 24);
    }
    return (int)len;
}

uint64_t pxe_get_time_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    }
    return 0;
}

void pxe_sleep_us(uint64_t us) {
    if (us == 0) return;
    struct timespec ts;
    ts.tv_sec = (time_t)(us / 1000000ull);
    ts.tv_nsec = (long)((us % 1000000ull) * 1000ull);
    nanosleep(&ts, NULL);
}
