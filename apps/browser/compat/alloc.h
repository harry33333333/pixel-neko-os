#ifndef BROWSER_COMPAT_ALLOC_H
#define BROWSER_COMPAT_ALLOC_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Small slab allocator + bump arena for Neko Browse.
 *
 * The SDK runtime heap (runtime_r3.c) is a first-fit linked list that gets
 * slow with high-frequency small allocations. bslab_alloc() carves small
 * blocks (<= BSLAB_MAX_SMALL bytes) out of 16 KiB slabs, and transparently
 * falls back to the SDK malloc/free for large blocks. All bslab_* pointers
 * must be released with bslab_free(), never with free().
 *
 * bslab_calloc/bslab_free are also the Mbed TLS platform allocator hooks.
 * Slab allocation is thread-safe (spinlock); arena allocation is not.
 */

#define BSLAB_MAX_SMALL 512u

void* bslab_alloc(size_t size);
void* bslab_calloc(size_t nmemb, size_t size);
void* bslab_realloc(void* ptr, size_t size);
void  bslab_free(void* ptr);

/* Diagnostics: total bytes handed out from slabs / large blocks and the
 * number of live slab pages. Any pointer may be NULL. */
void bslab_stats(size_t* slab_bytes, size_t* large_bytes, size_t* slab_pages);

/* Bump-pointer arena (one arena per document/parse task; no individual free). */
typedef struct bslab_arena_chunk bslab_arena_chunk_t;
typedef struct bslab_arena {
    bslab_arena_chunk_t* head;
    size_t chunk_size;
} bslab_arena_t;

void  bslab_arena_init(bslab_arena_t* arena, size_t chunk_size);
void* bslab_arena_alloc(bslab_arena_t* arena, size_t size);
void* bslab_arena_calloc(bslab_arena_t* arena, size_t nmemb, size_t size);
void  bslab_arena_reset(bslab_arena_t* arena);
void  bslab_arena_destroy(bslab_arena_t* arena);

#ifdef __cplusplus
}
#endif

#endif
