/*
 * Pixel Neko OS: mimalloc statistics / trimming glue for PXE_RUNTIME=posix.
 *
 * The allocator itself and the malloc/free/new/delete overrides are compiled
 * from apps/browser/third_party/mimalloc (src/static.c with -DMI_MALLOC_OVERRIDE
 * and the PXE primitive backend src/prim/pxe/prim.c).  This file adds the small
 * public API declared in <pxe/mimalloc.h>; it is linked from libmimalloc_pxe.a.
 */
#include <pxe/mimalloc.h>

#include <pxe/sys.h>

#include <mimalloc.h>
#include <mimalloc-stats.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static uint64_t pxe_mi_nonneg(int64_t value) {
    return value > 0 ? (uint64_t)value : 0;
}

int pxe_mimalloc_stats_get(pxe_mimalloc_stats_t* out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));

    mi_stats_t stats;
    mi_stats_init(&stats);
    if (!mi_stats_get(&stats)) return -1;

    out->allocated_current = pxe_mi_nonneg(stats.allocated.current);
    out->allocated_peak = pxe_mi_nonneg(stats.allocated.peak);
    out->allocated_total = pxe_mi_nonneg(stats.allocated.total);
    out->freed_total = pxe_mi_nonneg(stats.freed.total);
    out->reserved_current = pxe_mi_nonneg(stats.reserved.current);
    out->committed_current = pxe_mi_nonneg(stats.committed.current);
    out->pages_current = pxe_mi_nonneg(stats.pages.current);

    pxe_meminfo_t info;
    memset(&info, 0, sizeof(info));
    if (pxe_sys_query_meminfo(&info) == 0) {
        out->meminfo_valid = 1;
        out->process_resident_bytes = info.process_used_bytes;
        out->system_total_bytes = info.total_bytes;
        out->system_free_bytes = info.free_bytes;
        out->system_used_bytes = info.used_bytes;
        out->page_size = info.page_size;
    }
    return 0;
}

uint64_t pxe_mimalloc_allocated(void) {
    pxe_mimalloc_stats_t stats;
    return pxe_mimalloc_stats_get(&stats) == 0 ? stats.allocated_current : 0;
}

uint64_t pxe_mimalloc_peak(void) {
    pxe_mimalloc_stats_t stats;
    return pxe_mimalloc_stats_get(&stats) == 0 ? stats.allocated_peak : 0;
}

uint64_t pxe_mimalloc_resident(void) {
    pxe_mimalloc_stats_t stats;
    return pxe_mimalloc_stats_get(&stats) == 0 ? stats.process_resident_bytes : 0;
}

int pxe_mimalloc_trim(void) {
    /* Collect empty pages owned by the calling thread and force-purge free
     * arena slices of its subprocess (the PXE decommit path releases physical
     * pages via VM_UNMAP + VM_MAP). */
    mi_collect(true);
    /* Also visit every arena of the main subprocess (e.g. slices freed and
     * purged by other threads). */
    mi_arenas_purge();
    return 0;
}

void pxe_mimalloc_configure_purge(long purge_delay_ms, long arena_purge_mult) {
    if (purge_delay_ms >= 0) mi_option_set(mi_option_purge_delay, purge_delay_ms);
    if (arena_purge_mult >= 0) mi_option_set(mi_option_arena_purge_mult, arena_purge_mult);
}

const char* pxe_mimalloc_version(void) {
    return PXE_MIMALLOC_UPSTREAM_VERSION;
}
