#ifndef BNET_HOST_STUB_PXE_THREAD_H
#define BNET_HOST_STUB_PXE_THREAD_H
/* Minimal host-test stub for <pxe/thread.h> used by the legacy keep-alive pool
 * code in net/http.c. The legacy transport is never exercised by the mock
 * backend test; these functions are provided by support/stub_legacy.c. */
typedef struct { int dummy; } pxe_mutex_t;
#define PXE_MUTEX_INIT { 0 }
void pxe_mutex_lock(pxe_mutex_t* mtx);
void pxe_mutex_unlock(pxe_mutex_t* mtx);
#endif
