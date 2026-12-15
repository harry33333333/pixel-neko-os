#ifndef _PXE_PTHREAD_H
#define _PXE_PTHREAD_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <sys/types.h>
#include <pxe/thread.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * POSIX threads for Pixel Neko OS Ring 3 (sdk/libpxe/pthread.c).
 *
 * Threads are built on pxe_thread_create_ex()/join/exit and a user-space
 * futex implementation (pxe_futex_wait/pxe_futex_wake).  The implementation
 * is single-process (no process sharing), non-real-time and has no signals.
 * %fs is used to hold a pointer to the current thread descriptor, so C/C++
 * thread_local storage is not available yet.
 */

struct pxe_pthread;
typedef struct pxe_pthread* pthread_t;

#define PTHREAD_SCOPE_SYSTEM  0
#define PTHREAD_SCOPE_PROCESS 1

#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1

#define PTHREAD_PROCESS_PRIVATE 0
#define PTHREAD_PROCESS_SHARED  1

#define PTHREAD_MUTEX_NORMAL     0
#define PTHREAD_MUTEX_RECURSIVE  1
#define PTHREAD_MUTEX_ERRORCHECK 2
#define PTHREAD_MUTEX_DEFAULT    PTHREAD_MUTEX_NORMAL

#define PTHREAD_ONCE_INIT { 0 }
#define PTHREAD_KEYS_MAX 64
#define PTHREAD_DESTRUCTOR_ITERATIONS 4
#define PTHREAD_STACK_MIN 16384

typedef struct {
    int   detachstate;
    int   scope;
    int   policy;
    size_t stacksize;
} pthread_attr_t;

typedef struct {
    pxe_mutex_t lock;
    int         type;
    int         recursive_count;
    pthread_t   owner;
} pthread_mutex_t;

#define PTHREAD_MUTEX_INITIALIZER \
    { { 0u }, PTHREAD_MUTEX_NORMAL, 0, (pthread_t)0 }

typedef struct {
    int type;
} pthread_mutexattr_t;

typedef struct {
    pxe_cond_t cond;
    int        clock_id;
} pthread_cond_t;

#define PTHREAD_COND_INITIALIZER { { 0u }, 0 }

typedef struct {
    int clock_id;
} pthread_condattr_t;

typedef struct {
    volatile int state; /* 0 = not run, 1 = running, 2 = done */
} pthread_once_t;

typedef unsigned int pthread_key_t;

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  readers;
    pthread_cond_t  writers;
    unsigned        readers_count;
    unsigned        writers_waiting;
    int             writer_active;
} pthread_rwlock_t;

#define PTHREAD_RWLOCK_INITIALIZER \
    { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, \
      PTHREAD_COND_INITIALIZER, 0u, 0u, 0 }

typedef struct {
    int dummy;
} pthread_rwlockattr_t;

/* Thread lifecycle */
int  pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                    void* (*start_routine)(void*), void* arg);
int  pthread_join(pthread_t thread, void** retval);
int  pthread_detach(pthread_t thread);
void pthread_exit(void* retval) __attribute__((noreturn));
pthread_t pthread_self(void);
int  pthread_equal(pthread_t t1, pthread_t t2);
int  pthread_attr_init(pthread_attr_t* attr);
int  pthread_attr_destroy(pthread_attr_t* attr);
int  pthread_attr_setdetachstate(pthread_attr_t* attr, int detachstate);
int  pthread_attr_getdetachstate(const pthread_attr_t* attr, int* detachstate);
int  pthread_attr_setstacksize(pthread_attr_t* attr, size_t stacksize);
int  pthread_attr_getstacksize(const pthread_attr_t* attr, size_t* stacksize);
int  pthread_attr_setscope(pthread_attr_t* attr, int scope);
int  pthread_attr_setschedpolicy(pthread_attr_t* attr, int policy);
int  pthread_attr_setguardsize(pthread_attr_t* attr, size_t guardsize);

/* Mutexes */
int  pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr);
int  pthread_mutex_destroy(pthread_mutex_t* mutex);
int  pthread_mutex_lock(pthread_mutex_t* mutex);
int  pthread_mutex_trylock(pthread_mutex_t* mutex);
int  pthread_mutex_timedlock(pthread_mutex_t* mutex, const struct timespec* abstime);
int  pthread_mutex_unlock(pthread_mutex_t* mutex);
int  pthread_mutexattr_init(pthread_mutexattr_t* attr);
int  pthread_mutexattr_destroy(pthread_mutexattr_t* attr);
int  pthread_mutexattr_settype(pthread_mutexattr_t* attr, int type);
int  pthread_mutexattr_gettype(const pthread_mutexattr_t* attr, int* type);
int  pthread_mutexattr_setpshared(pthread_mutexattr_t* attr, int pshared);

/* Condition variables */
int  pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr);
int  pthread_cond_destroy(pthread_cond_t* cond);
int  pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex);
int  pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex,
                            const struct timespec* abstime);
int  pthread_cond_signal(pthread_cond_t* cond);
int  pthread_cond_broadcast(pthread_cond_t* cond);
int  pthread_condattr_init(pthread_condattr_t* attr);
int  pthread_condattr_destroy(pthread_condattr_t* attr);
int  pthread_condattr_setclock(pthread_condattr_t* attr, clockid_t clock_id);
int  pthread_condattr_getclock(const pthread_condattr_t* attr, clockid_t* clock_id);

/* Once */
int  pthread_once(pthread_once_t* once_control, void (*init_routine)(void));

/* Thread-specific data */
int  pthread_key_create(pthread_key_t* key, void (*destructor)(void*));
int  pthread_key_delete(pthread_key_t key);
void* pthread_getspecific(pthread_key_t key);
int  pthread_setspecific(pthread_key_t key, const void* value);

/* Reader/writer locks */
int  pthread_rwlock_init(pthread_rwlock_t* rwlock, const pthread_rwlockattr_t* attr);
int  pthread_rwlock_destroy(pthread_rwlock_t* rwlock);
int  pthread_rwlock_rdlock(pthread_rwlock_t* rwlock);
int  pthread_rwlock_tryrdlock(pthread_rwlock_t* rwlock);
int  pthread_rwlock_wrlock(pthread_rwlock_t* rwlock);
int  pthread_rwlock_trywrlock(pthread_rwlock_t* rwlock);
int  pthread_rwlock_unlock(pthread_rwlock_t* rwlock);
int  pthread_rwlockattr_init(pthread_rwlockattr_t* attr);
int  pthread_rwlockattr_destroy(pthread_rwlockattr_t* attr);

#ifdef __cplusplus
}
#endif

#endif /* _PXE_PTHREAD_H */
