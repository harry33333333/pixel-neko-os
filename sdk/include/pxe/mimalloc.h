#ifndef _PXE_MIMALLOC_H
#define _PXE_MIMALLOC_H

/*
 * Pixel Neko OS mimalloc integration (PXE_RUNTIME=posix, opt-in).
 *
 * Link sdk/lib/libmimalloc_pxe.a before sdk/lib/libpxec.a (for example with
 * PXE_ALLOC=mimalloc in pxe_app.mk) to replace the picolibc nano allocator
 * with mimalloc 3.7.2 (MIT).  Classic apps never link this library.
 *
 * The library provides strong malloc/free/calloc/realloc/aligned_alloc/
 * posix_memalign/memalign/valloc/pvalloc/malloc_usable_size definitions and
 * the Itanium C++ operator new/delete entry points; libc++'s weak operators
 * resolve to these when it is linked after libmimalloc_pxe.a.
 *
 * This header exposes memory-pressure information for the browser.  The
 * numbers come from two sources:
 *   - mimalloc's own statistics (allocated/reserved/committed bytes; committed
 *     is virtual commitment, and with PXE eager mappings it tracks pages that
 *     mimalloc has committed for reuse, not physical pages);
 *   - the kernel SYS_QUERY(MEMINFO) result: process_used_bytes is the current
 *     number of physical pages mapped by this process, the most direct
 *     resident measure available on PXE.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Upstream mimalloc version vendored under apps/browser/third_party/mimalloc. */
#define PXE_MIMALLOC_UPSTREAM_VERSION "3.7.2"

typedef struct pxe_mimalloc_stats_s {
    /* Bytes currently live in mimalloc (its `allocated` statistic: usable
     * block bytes including mimalloc's internal rounding). */
    uint64_t allocated_current;
    uint64_t allocated_peak;
    uint64_t allocated_total;       /* cumulative bytes handed out */
    uint64_t freed_total;           /* cumulative bytes freed */

    /* Virtual memory held by mimalloc from VM_MAP. */
    uint64_t reserved_current;
    uint64_t committed_current;     /* virtual commit, not physical pages */

    uint64_t pages_current;         /* number of mimalloc pages */

    /* Kernel SYS_QUERY(MEMINFO) values; valid when meminfo_valid == 1. */
    uint64_t process_resident_bytes; /* physical pages mapped by this process */
    uint64_t system_total_bytes;
    uint64_t system_free_bytes;
    uint64_t system_used_bytes;
    uint32_t page_size;
    uint32_t meminfo_valid;
} pxe_mimalloc_stats_t;

#define PXE_MIMALLOC_STATS_INIT { 0 }

/* Fill *out with allocator and memory-pressure statistics.
 * Returns 0 on success, -1 when out is NULL or mimalloc stats are unavailable. */
int pxe_mimalloc_stats_get(pxe_mimalloc_stats_t* out);

/* Convenience accessors.  They return 0 if statistics cannot be read. */
uint64_t pxe_mimalloc_allocated(void);   /* allocated_current */
uint64_t pxe_mimalloc_peak(void);        /* allocated_peak */
uint64_t pxe_mimalloc_resident(void);    /* process_resident_bytes (kernel) */

/* Force mimalloc to collect empty pages and purge/decommit free arena slices.
 * On PXE a decommit is VM_UNMAP followed by VM_MAP at the same address, so
 * resident physical pages are returned to the kernel and reused lazily.  This
 * does not free live allocations.  Safe to call from any thread; returns 0. */
int pxe_mimalloc_trim(void);

/* Tune mimalloc page/arena purge delays (in milliseconds and multiplier).
 * Pass a negative value to leave an option unchanged. */
void pxe_mimalloc_configure_purge(long purge_delay_ms, long arena_purge_mult);

/* "3.7.2" (same as PXE_MIMALLOC_UPSTREAM_VERSION). */
const char* pxe_mimalloc_version(void);

#ifdef __cplusplus
}
#endif

#endif /* _PXE_MIMALLOC_H */
