/*
 * Transport backend registry and priority queue (B1 seam).
 * The legacy HTTP/1.1+TLS backend lives in http.c; a curl multi backend can
 * register its bnet_transport_ops_t implementation here once it lands.
 */
#include "transport.h"

#include <stdlib.h>
#include <string.h>

#define BNET_MAX_BACKENDS 8

static const bnet_transport_ops_t* g_backend_ops[BNET_MAX_BACKENDS];
static int g_active_backend = BNET_BACKEND;

int bnet_transport_backend(void) { return g_active_backend; }

const char* bnet_transport_backend_name(void) {
    const bnet_transport_ops_t* ops = bnet_transport_ops(g_active_backend);
    if (ops && ops->name) return ops->name;
    return g_active_backend == BNET_BACKEND_CURL ? "curl" : "legacy";
}

int bnet_transport_supports_http2(void) {
    const bnet_transport_ops_t* ops = bnet_transport_ops(g_active_backend);
    return (ops && ops->supports_http2) ? 1 : 0;
}

int bnet_transport_alpn_h2_requested(void) {
    /* The legacy custom HTTP/1.1 client cannot speak HTTP/2, so it must not
     * advertise h2 via ALPN. Backends that support h2 request it themselves. */
    const bnet_transport_ops_t* ops = bnet_transport_ops(g_active_backend);
    return (ops && ops->supports_http2) ? 1 : 0;
}

const bnet_transport_ops_t* bnet_transport_ops(int backend) {
    if (backend < 0 || backend >= BNET_MAX_BACKENDS) return NULL;
    return g_backend_ops[backend];
}

int bnet_transport_register_ops(int backend, const bnet_transport_ops_t* ops) {
    if (backend < 0 || backend >= BNET_MAX_BACKENDS) return -1;
    if (!ops || !ops->fetch) return -1;
    if (ops->abi_version != BNET_TRANSPORT_ABI_VERSION) return -1;
    g_backend_ops[backend] = ops;
    return 0;
}

int bnet_transport_set_active_backend(int backend) {
    if (backend < 0 || backend >= BNET_MAX_BACKENDS) return -1;
    g_active_backend = backend;
    return 0;
}

void bnet_transport_reset_for_tests(void) {
    memset(g_backend_ops, 0, sizeof(g_backend_ops));
    g_active_backend = BNET_BACKEND;
}

/* =========================================================================
 * Priority queue: urgent (lower value) first, FIFO within a priority.
 * ========================================================================= */

typedef struct {
    int      priority;
    uint64_t seq;
    uint64_t id;
    void*    user;
} prio_item_t;

struct bnet_prio_queue {
    prio_item_t* items;
    size_t count;
    size_t cap;
    uint64_t next_seq;
};

bnet_prio_queue_t* bnet_prio_queue_new(void) {
    return (bnet_prio_queue_t*)calloc(1, sizeof(bnet_prio_queue_t));
}

void bnet_prio_queue_free(bnet_prio_queue_t* q) {
    if (!q) return;
    free(q->items);
    free(q);
}

int bnet_prio_queue_push(bnet_prio_queue_t* q, int priority, uint64_t id, void* user) {
    if (!q) return -1;
    if (q->count == q->cap) {
        size_t ncap = q->cap ? q->cap * 2 : 16;
        prio_item_t* ni = (prio_item_t*)realloc(q->items, ncap * sizeof(*ni));
        if (!ni) return -1;
        q->items = ni;
        q->cap = ncap;
    }
    prio_item_t* it = &q->items[q->count++];
    it->priority = priority;
    it->seq = q->next_seq++;
    it->id = id;
    it->user = user;
    return 0;
}

void* bnet_prio_queue_pop(bnet_prio_queue_t* q, uint64_t* out_id, int* out_priority) {
    if (!q || q->count == 0) return NULL;
    size_t best = 0;
    for (size_t i = 1; i < q->count; i++) {
        if (q->items[i].priority < q->items[best].priority ||
            (q->items[i].priority == q->items[best].priority &&
             q->items[i].seq < q->items[best].seq)) {
            best = i;
        }
    }
    prio_item_t it = q->items[best];
    for (size_t i = best + 1; i < q->count; i++) q->items[i - 1] = q->items[i];
    q->count--;
    if (out_id) *out_id = it.id;
    if (out_priority) *out_priority = it.priority;
    return it.user;
}

int bnet_prio_queue_remove(bnet_prio_queue_t* q, uint64_t id) {
    if (!q) return -1;
    for (size_t i = 0; i < q->count; i++) {
        if (q->items[i].id != id) continue;
        for (size_t k = i + 1; k < q->count; k++) q->items[k - 1] = q->items[k];
        q->count--;
        return 1;
    }
    return 0;
}

size_t bnet_prio_queue_count(const bnet_prio_queue_t* q) {
    return q ? q->count : 0;
}
