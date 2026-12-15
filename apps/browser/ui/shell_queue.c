/* Thread-safe bounded message queues for the Neko Browse v3 shell. */
#include "shell_ipc.h"
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define BQ_PAUSE() __builtin_ia32_pause()
#else
#define BQ_PAUSE() ((void)0)
#endif

static void bq_lock(bqueue_t* q) {
    while (__atomic_test_and_set(&q->lock, __ATOMIC_ACQUIRE))
        BQ_PAUSE();
}

static void bq_unlock(bqueue_t* q) {
    __atomic_clear(&q->lock, __ATOMIC_RELEASE);
}

int bq_init(bqueue_t* q, void* storage, uint32_t cap, uint32_t slot_size) {
    if (!q || !storage || slot_size == 0) return -1;
    if (cap < 2 || (cap & (cap - 1)) != 0) return -1;
    memset(q, 0, sizeof(*q));
    q->cap = cap;
    q->mask = cap - 1;
    q->slot_size = slot_size;
    q->slots = (uint8_t*)storage;
    return 0;
}

void bq_reset(bqueue_t* q) {
    if (!q) return;
    bq_lock(q);
    q->head = 0;
    q->tail = 0;
    q->dropped = 0;
    bq_unlock(q);
}

int bq_push(bqueue_t* q, const void* item) {
    if (!q || !q->slots || !item) return -1;
    int rc = 0;
    bq_lock(q);
    if (q->head - q->tail >= q->cap) {
        q->dropped++;
        rc = -1;
    } else {
        memcpy(q->slots + (size_t)(q->head & q->mask) * q->slot_size, item, q->slot_size);
        __atomic_store_n(&q->head, q->head + 1, __ATOMIC_RELEASE);
    }
    bq_unlock(q);
    return rc;
}

int bq_pop(bqueue_t* q, void* out) {
    if (!q || !q->slots || !out) return 0;
    int rc = 0;
    bq_lock(q);
    if (q->head != q->tail) {
        memcpy(out, q->slots + (size_t)(q->tail & q->mask) * q->slot_size, q->slot_size);
        __atomic_store_n(&q->tail, q->tail + 1, __ATOMIC_RELEASE);
        rc = 1;
    }
    bq_unlock(q);
    return rc;
}

uint32_t bq_count(const bqueue_t* q) {
    if (!q) return 0;
    uint32_t head = __atomic_load_n(&q->head, __ATOMIC_ACQUIRE);
    uint32_t tail = __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE);
    return head - tail;
}

uint32_t bq_dropped(const bqueue_t* q) {
    if (!q) return 0;
    return __atomic_load_n(&q->dropped, __ATOMIC_RELAXED);
}

static size_t bmsg_copy_utf8(char* dst, size_t cap, const char* s) {
    if (!dst || cap == 0) return 0;
    if (!s) { dst[0] = 0; return 0; }
    size_t n = strlen(s);
    if (n >= cap) {
        n = cap - 1;
        /* Do not split a multi-byte UTF-8 sequence. */
        while (n > 0 && (((unsigned char)s[n]) & 0xC0) == 0x80) n--;
    }
    memcpy(dst, s, n);
    dst[n] = 0;
    return n;
}

void bmsg_set_text(bmsg_t* m, const char* s) {
    if (!m) return;
    bmsg_copy_utf8(m->text, sizeof(m->text), s);
}

void bmsg_set_text2(bmsg_t* m, const char* s) {
    if (!m) return;
    bmsg_copy_utf8(m->text2, sizeof(m->text2), s);
}

void bmsg_set_data(bmsg_t* m, const char* data, uint32_t len) {
    if (!m) return;
    if (m->data) { free(m->data); m->data = NULL; m->data_len = 0; }
    if (!data || len == 0) return;
    char* copy = (char*)malloc((size_t)len + 1);
    if (!copy) return;
    memcpy(copy, data, len);
    copy[len] = 0;
    m->data = copy;
    m->data_len = len;
}

void bmsg_free(bmsg_t* m) {
    if (!m) return;
    if (m->data) free(m->data);
    m->data = NULL;
    m->data_len = 0;
}

void bmsg_free_all(bmsg_t* m) {
    if (!m) return;
    if (m->ptr && m->type == BMSG_FRAME) {
        bframe_t* f = (bframe_t*)m->ptr;
        if (f->release) f->release(f);
    }
    if (m->data) free(m->data);
    m->data = NULL;
    m->data_len = 0;
    m->ptr = NULL;
}
