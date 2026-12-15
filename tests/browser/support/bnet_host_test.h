#ifndef BNET_HOST_TEST_H
#define BNET_HOST_TEST_H

/* Host-side (Linux/MSYS gcc) implementation of the browser network services
 * portability layer, used by tests/browser unit tests with -DBNET_HOST_TEST. */
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef pthread_mutex_t bnet_mutex_t;
typedef pthread_cond_t  bnet_cond_t;
#define BNET_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
#define BNET_COND_INIT  PTHREAD_COND_INITIALIZER

void bnet_mutex_init(bnet_mutex_t* m);
void bnet_mutex_destroy(bnet_mutex_t* m);
void bnet_mutex_lock(bnet_mutex_t* m);
void bnet_mutex_unlock(bnet_mutex_t* m);
void bnet_cond_init(bnet_cond_t* c);
void bnet_cond_destroy(bnet_cond_t* c);
int  bnet_cond_timedwait(bnet_cond_t* c, bnet_mutex_t* m, uint64_t timeout_ms);
void bnet_cond_broadcast(bnet_cond_t* c);

int64_t  bnet_time_sec(void);
uint64_t bnet_mono_ms(void);

int bnet_fs_read(const char* path, void** out_buf, size_t* out_len, size_t max_len);
int bnet_fs_write_atomic(const char* path, const void* data, size_t len);
int bnet_fs_mkdir_p(const char* path);
int bnet_fs_exists(const char* path);
int bnet_fs_unlink(const char* path);
int bnet_fs_rename(const char* src, const char* dst);
int bnet_fs_listdir(const char* path, int (*cb)(const char* name, void* user), void* user);
int bnet_fs_is_readonly(void);
int bnet_fs_system_path(const char* rel, char* out, size_t cap);

/* Test helpers: fake wall clock (epoch seconds). */
void bnet_host_set_time(int64_t epoch);
void bnet_host_reset_time(void);

#ifdef __cplusplus
}
#endif

#endif
