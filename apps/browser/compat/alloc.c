/*
 * Neko Browse slab + arena allocator (Ring 3, freestanding).
 *
 * Unlike libc malloc in the SDK runtime (a singly linked first-fit list),
 * this allocator serves high-frequency small blocks from per-size-class
 * free lists carved out of 16 KiB slabs. Large blocks fall back to the
 * SDK heap. All large blocks carry a 16-byte header so bslab_free() can
 * tell them apart from slab blocks and so realloc() knows the old size.
 */
#include <alloc.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <pxe/mem.h>

#define BSLAB_REGION       16384u
#define BSLAB_PAGE_MAGIC   0x42534C42u /* 'BSLB' */
#define BSLAB_LARGE_MAGIC  0x424C5247u /* 'BLRG' */
#define BSLAB_NUM_CLASSES  10

static const uint16_t g_class_sizes[BSLAB_NUM_CLASSES] = {
    16, 32, 48, 64, 96, 128, 192, 256, 384, 512
};

typedef struct bslab_page {
    uint32_t magic;
    uint32_t class_idx;
    uint32_t capacity;
    uint32_t reserved;
    size_t   chunk_size;
    size_t   data_offset;
} bslab_page_t;

typedef struct bslab_large {
    uint64_t magic;
    uint64_t size;
    uint64_t reserved;
    uint64_t reserved2;
} bslab_large_t;

static void* g_free_lists[BSLAB_NUM_CLASSES];
static volatile uint32_t g_slab_lock;
static size_t g_slab_bytes;
static size_t g_large_bytes;
static size_t g_slab_pages;

static inline void slab_lock(void) {
    while (__atomic_exchange_n(&g_slab_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        __asm__ volatile("pause" ::: "memory");
    }
}

static inline void slab_unlock(void) {
    __atomic_store_n(&g_slab_lock, 0u, __ATOMIC_RELEASE);
}

static int class_for_size(size_t size) {
    for (int i = 0; i < BSLAB_NUM_CLASSES; i++) {
        if (size <= g_class_sizes[i]) return i;
    }
    return -1;
}

static uint8_t* slab_new_page(int cls) {
    size_t chunk = g_class_sizes[cls];
    void* raw = malloc(BSLAB_REGION * 2u);
    if (!raw) return NULL;
    uintptr_t base = ((uintptr_t)raw + BSLAB_REGION - 1u) &
                     ~(uintptr_t)(BSLAB_REGION - 1u);
    bslab_page_t* pg = (bslab_page_t*)base;
    size_t dlen = sizeof(bslab_page_t);
    size_t data_off = (dlen + chunk - 1u) / chunk * chunk;
    if (data_off < chunk) data_off = chunk;
    pg->magic = BSLAB_PAGE_MAGIC;
    pg->class_idx = (uint32_t)cls;
    pg->chunk_size = chunk;
    pg->data_offset = data_off;
    pg->reserved = 0;
    pg->capacity = (uint32_t)((BSLAB_REGION - data_off) / chunk);

    uint8_t* data = (uint8_t*)base + data_off;
    slab_lock();
    g_slab_pages++;
    for (uint32_t i = 0; i < pg->capacity; i++) {
        uint8_t* c = data + (size_t)i * chunk;
        *(void**)c = g_free_lists[cls];
        g_free_lists[cls] = c;
    }
    slab_unlock();
    return data;
}

static void* large_alloc(size_t size) {
    if (size > ((size_t)-1) - sizeof(bslab_large_t)) return NULL;
    bslab_large_t* hdr = (bslab_large_t*)malloc(sizeof(bslab_large_t) + size);
    if (!hdr) return NULL;
    hdr->magic = BSLAB_LARGE_MAGIC;
    hdr->size = size;
    hdr->reserved = 0;
    hdr->reserved2 = 0;
    slab_lock();
    g_large_bytes += size;
    slab_unlock();
    return (void*)(hdr + 1);
}

void* bslab_alloc(size_t size) {
    if (size == 0) size = 1;
    int cls = class_for_size(size);
    if (cls < 0) return large_alloc(size);

    slab_lock();
    void* p = g_free_lists[cls];
    if (p) {
        g_free_lists[cls] = *(void**)p;
        g_slab_bytes += g_class_sizes[cls];
        slab_unlock();
        return p;
    }
    slab_unlock();

    if (!slab_new_page(cls)) return NULL;

    slab_lock();
    p = g_free_lists[cls];
    if (p) {
        g_free_lists[cls] = *(void**)p;
        g_slab_bytes += g_class_sizes[cls];
    }
    slab_unlock();
    return p;
}

void* bslab_calloc(size_t nmemb, size_t size) {
    if (nmemb != 0 && size > ((size_t)-1) / nmemb) return NULL;
    size_t total = nmemb * size;
    if (total == 0) total = 1;
    void* p = bslab_alloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void bslab_free(void* ptr) {
    if (!ptr) return;
    uint8_t* p = (uint8_t*)ptr;
    uintptr_t base = (uintptr_t)p & ~(uintptr_t)(BSLAB_REGION - 1u);
    bslab_page_t* pg = (bslab_page_t*)base;
    if (pg->magic == BSLAB_PAGE_MAGIC) {
        uint32_t cls = pg->class_idx;
        if (cls < BSLAB_NUM_CLASSES && pg->chunk_size == g_class_sizes[cls]) {
            slab_lock();
            *(void**)p = g_free_lists[cls];
            g_free_lists[cls] = p;
            if (g_slab_bytes >= pg->chunk_size) g_slab_bytes -= pg->chunk_size;
            slab_unlock();
            return;
        }
    }
    bslab_large_t* hdr = ((bslab_large_t*)p) - 1;
    if (hdr->magic == BSLAB_LARGE_MAGIC) {
        slab_lock();
        if (g_large_bytes >= hdr->size) g_large_bytes -= hdr->size;
        slab_unlock();
        hdr->magic = 0;
        free(hdr);
        return;
    }
    /* Foreign pointer: be forgiving and hand it to the SDK heap. */
    free(ptr);
}

void* bslab_realloc(void* ptr, size_t size) {
    if (!ptr) return bslab_alloc(size);
    if (size == 0) {
        bslab_free(ptr);
        return NULL;
    }
    uint8_t* p = (uint8_t*)ptr;
    uintptr_t base = (uintptr_t)p & ~(uintptr_t)(BSLAB_REGION - 1u);
    bslab_page_t* pg = (bslab_page_t*)base;
    if (pg->magic == BSLAB_PAGE_MAGIC && pg->class_idx < BSLAB_NUM_CLASSES &&
        pg->chunk_size == g_class_sizes[pg->class_idx]) {
        size_t old = pg->chunk_size;
        if (size <= old) return ptr;
        void* np = bslab_alloc(size);
        if (!np) return NULL;
        memcpy(np, ptr, old);
        bslab_free(ptr);
        return np;
    }
    bslab_large_t* hdr = ((bslab_large_t*)p) - 1;
    if (hdr->magic == BSLAB_LARGE_MAGIC) {
        size_t old = (size_t)hdr->size;
        if (size <= BSLAB_MAX_SMALL) {
            void* np = bslab_alloc(size);
            if (!np) return NULL;
            memcpy(np, ptr, old < size ? old : size);
            bslab_free(ptr);
            return np;
        }
        if (size > ((size_t)-1) - sizeof(bslab_large_t)) return NULL;
        bslab_large_t* nh = (bslab_large_t*)realloc(hdr, sizeof(bslab_large_t) + size);
        if (!nh) return NULL;
        slab_lock();
        if (g_large_bytes >= old) g_large_bytes = g_large_bytes - old + size;
        slab_unlock();
        nh->magic = BSLAB_LARGE_MAGIC;
        nh->size = size;
        return (void*)(nh + 1);
    }
    return NULL;
}

void bslab_stats(size_t* slab_bytes, size_t* large_bytes, size_t* slab_pages) {
    slab_lock();
    if (slab_bytes) *slab_bytes = g_slab_bytes;
    if (large_bytes) *large_bytes = g_large_bytes;
    if (slab_pages) *slab_pages = g_slab_pages;
    slab_unlock();
}

/* =========================================================================
 * Bump-pointer arena
 * ========================================================================= */

struct bslab_arena_chunk {
    struct bslab_arena_chunk* next;
    size_t used;
    size_t cap;
    size_t reserved;
    uint8_t data[];
};

void bslab_arena_init(bslab_arena_t* arena, size_t chunk_size) {
    if (!arena) return;
    arena->head = NULL;
    arena->chunk_size = chunk_size ? chunk_size : 4096u;
}

void* bslab_arena_alloc(bslab_arena_t* arena, size_t size) {
    if (!arena) return NULL;
    size_t need = (size + 15u) & ~(size_t)15u;
    if (need == 0) need = 16u;
    bslab_arena_chunk_t* c = arena->head;
    if (c && c->cap - c->used >= need) {
        uint8_t* p = c->data + c->used;
        c->used += need;
        return p;
    }
    size_t cs = arena->chunk_size ? arena->chunk_size : 4096u;
    if (need > cs) cs = need;
    if (cs > ((size_t)-1) - sizeof(bslab_arena_chunk_t)) return NULL;
    bslab_arena_chunk_t* nc = (bslab_arena_chunk_t*)malloc(sizeof(bslab_arena_chunk_t) + cs);
    if (!nc) return NULL;
    nc->next = arena->head;
    nc->used = need;
    nc->cap = cs;
    nc->reserved = 0;
    arena->head = nc;
    return nc->data;
}

void* bslab_arena_calloc(bslab_arena_t* arena, size_t nmemb, size_t size) {
    if (nmemb != 0 && size > ((size_t)-1) / nmemb) return NULL;
    size_t total = nmemb * size;
    void* p = bslab_arena_alloc(arena, total);
    if (p && total) memset(p, 0, total);
    return p;
}

void bslab_arena_reset(bslab_arena_t* arena) {
    if (!arena) return;
    bslab_arena_chunk_t* c = arena->head;
    while (c) {
        bslab_arena_chunk_t* next = c->next;
        free(c);
        c = next;
    }
    arena->head = NULL;
}

void bslab_arena_destroy(bslab_arena_t* arena) {
    bslab_arena_reset(arena);
    if (arena) arena->chunk_size = 0;
}
