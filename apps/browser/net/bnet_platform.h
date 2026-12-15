#ifndef BROWSER_NET_PLATFORM_H
#define BROWSER_NET_PLATFORM_H

/*
 * Tiny portability layer shared by the browser network services (CookieJar,
 * HTTP cache, localStorage, HSTS).  The browser build implements these on top
 * of the PXE SDK (net/platform.c); host-side unit tests compile the services
 * with -DBNET_HOST_TEST and provide tests/browser/support/bnet_host_test.c.
 */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef BNET_HOST_TEST
#include "bnet_host_test.h"
#else
#include <pxe/thread.h>

typedef pxe_mutex_t bnet_mutex_t;
typedef pxe_cond_t  bnet_cond_t;
#define BNET_MUTEX_INIT PXE_MUTEX_INIT
#define BNET_COND_INIT  PXE_COND_INIT

void bnet_mutex_init(bnet_mutex_t* m);
void bnet_mutex_destroy(bnet_mutex_t* m);
void bnet_mutex_lock(bnet_mutex_t* m);
void bnet_mutex_unlock(bnet_mutex_t* m);
void bnet_cond_init(bnet_cond_t* c);
void bnet_cond_destroy(bnet_cond_t* c);
/* Waits until broadcast or timeout_ms elapses. Caller holds the mutex. */
int  bnet_cond_timedwait(bnet_cond_t* c, bnet_mutex_t* m, uint64_t timeout_ms);
void bnet_cond_broadcast(bnet_cond_t* c);
#endif

/* Wall clock in seconds since the Unix epoch (UTC, NTP-corrected when the
 * kernel exposes pxe_get_unix_time_ms()). Used for cookie/HSTS/cache expiry. */
int64_t  bnet_time_sec(void);
/* Monotonic milliseconds (debounce timers, in-flight waits). */
uint64_t bnet_mono_ms(void);

/* Filesystem helpers: paths use the PXE "<drive>:\dir\file" convention. */
int bnet_fs_read(const char* path, void** out_buf, size_t* out_len, size_t max_len);
int bnet_fs_write_atomic(const char* path, const void* data, size_t len);
int bnet_fs_mkdir_p(const char* path);
int bnet_fs_exists(const char* path);
int bnet_fs_unlink(const char* path);
int bnet_fs_rename(const char* src, const char* dst);
/* Calls cb(name, user) for each entry except "."/"..". Stops when cb != 0. */
int bnet_fs_listdir(const char* path, int (*cb)(const char* name, void* user), void* user);
/* 1 when the system drive is read-only (Live CD boot): persist in memory only. */
int bnet_fs_is_readonly(void);
/* "<sysdrive>:\<rel>" helper. */
int bnet_fs_system_path(const char* rel, char* out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
