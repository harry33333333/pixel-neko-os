/*
 * Pixel Neko OS Ring 3 POSIX threads (pthreads) on top of <pxe/thread.h>.
 *
 * Threads use pxe_thread_create_ex()/pxe_thread_join()/pxe_thread_exit() and
 * the kernel futex primitives.  Mutexes/condition variables use the classic
 * PXE futex implementation (sdk/libpxe/thread.c), extended with recursive /
 * error-checking mutex types, once, keys, rwlocks and thread attributes.
 *
 * %fs holds a pointer to the current struct pxe_pthread (field `self`), so
 * pthread_self() can identify the running thread.  Full C/C++ thread_local
 * (PT_TLS) storage is not implemented yet.
 */
#include "pxe_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pthread.h>
#include <pxe/thread.h>
#include <pxe/sys.h>

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 4
#endif

#define PXE_PTHREAD_DEFAULT_STACK (256u * 1024u)

enum {
    PTH_RUNNING = 0,
    PTH_FINISHED = 1,
    PTH_DETACHED_RUNNING = 2,
    PTH_DETACHED_FINISHED = 3
};

struct pxe_pthread {
    struct pxe_pthread* self;          /* at %fs:0 */
    pxe_thread_t ktid;
    void* (*start)(void*);
    void* arg;
    void* retval;
    volatile int state;
    void* specific[PTHREAD_KEYS_MAX];
};

static struct pxe_pthread g_main_thread = {
    .self = &g_main_thread,
    .ktid = 0,
    .state = PTH_RUNNING
};

/* 0 = not initialised, 1 = %fs based pthread_self works, -1 = fallback */
static volatile int g_fs_ready = 0;

static void ensure_main_tls(void) {
    if (__atomic_load_n(&g_fs_ready, __ATOMIC_ACQUIRE) != 0) return;
    int rc = pxe_thread_set_tls(&g_main_thread);
    int ready = (rc == 0) ? 1 : -1;
    __atomic_store_n(&g_fs_ready, ready, __ATOMIC_RELEASE);
}

static struct pxe_pthread* current_thread(void) {
    if (__atomic_load_n(&g_fs_ready, __ATOMIC_ACQUIRE) == 0) ensure_main_tls();
    if (__atomic_load_n(&g_fs_ready, __ATOMIC_ACQUIRE) == 1) {
        struct pxe_pthread* self = NULL;
        __asm__ volatile("mov %%fs:0, %0" : "=r"(self));
        if (self) return self;
    }
    return &g_main_thread;
}

/* =========================================================================
 * Thread-specific data (pthread keys)
 * ========================================================================= */

static struct {
    void (*destructor)(void*);
    volatile int used;
} g_keys[PTHREAD_KEYS_MAX];

static volatile int g_key_lock = 0;

static void key_lock(void) {
    while (__atomic_exchange_n(&g_key_lock, 1, __ATOMIC_ACQUIRE) != 0) {
        __asm__ volatile("pause" ::: "memory");
    }
}

static void key_unlock(void) {
    __atomic_store_n(&g_key_lock, 0, __ATOMIC_RELEASE);
}

int pthread_key_create(pthread_key_t* key, void (*destructor)(void*)) {
    if (!key) return EINVAL;
    key_lock();
    for (unsigned i = 0; i < PTHREAD_KEYS_MAX; ++i) {
        if (!g_keys[i].used) {
            g_keys[i].destructor = destructor;
            __atomic_store_n(&g_keys[i].used, 1, __ATOMIC_RELEASE);
            key_unlock();
            *key = i;
            return 0;
        }
    }
    key_unlock();
    return EAGAIN;
}

int pthread_key_delete(pthread_key_t key) {
    if (key >= PTHREAD_KEYS_MAX) return EINVAL;
    key_lock();
    g_keys[key].used = 0;
    g_keys[key].destructor = NULL;
    key_unlock();
    return 0;
}

void* pthread_getspecific(pthread_key_t key) {
    if (key >= PTHREAD_KEYS_MAX) return NULL;
    return current_thread()->specific[key];
}

int pthread_setspecific(pthread_key_t key, const void* value) {
    if (key >= PTHREAD_KEYS_MAX) return EINVAL;
    if (!__atomic_load_n(&g_keys[key].used, __ATOMIC_ACQUIRE)) return EINVAL;
    current_thread()->specific[key] = (void*)value;
    return 0;
}

static void run_key_destructors(struct pxe_pthread* th) {
    for (int iter = 0; iter < PTHREAD_DESTRUCTOR_ITERATIONS; ++iter) {
        int ran = 0;
        for (unsigned i = 0; i < PTHREAD_KEYS_MAX; ++i) {
            void* value = th->specific[i];
            if (!value) continue;
            key_lock();
            void (*dtor)(void*) = g_keys[i].used ? g_keys[i].destructor : NULL;
            key_unlock();
            if (!dtor) continue;
            th->specific[i] = NULL;
            dtor(value);
            ran = 1;
        }
        if (!ran) break;
    }
}

/* =========================================================================
 * Thread lifecycle
 * ========================================================================= */

static void* pthread_trampoline(void* raw) {
    struct pxe_pthread* th = (struct pxe_pthread*)raw;
    void* ret = th->start ? th->start(th->arg) : NULL;
    pthread_exit(ret);
}

static void thread_finish(struct pxe_pthread* th, void* retval) {
    th->retval = retval;
    for (;;) {
        int s = __atomic_load_n(&th->state, __ATOMIC_ACQUIRE);
        if (s == PTH_RUNNING) {
            if (__atomic_compare_exchange_n(&th->state, &s, PTH_FINISHED, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                (void)pxe_futex_wake((volatile uint32_t*)&th->state, INT_MAX);
                return;
            }
        } else if (s == PTH_DETACHED_RUNNING) {
            if (__atomic_compare_exchange_n(&th->state, &s, PTH_DETACHED_FINISHED, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                /* Detached: nobody will join this descriptor.  The kernel
                 * thread record is reclaimed when the process exits. */
                free(th);
                return;
            }
        } else {
            return;
        }
    }
}

void pthread_exit(void* retval) {
    struct pxe_pthread* th = current_thread();
    run_key_destructors(th);
    thread_finish(th, retval);
    pxe_thread_exit(0);
    for (;;) __asm__ volatile("pause");
}

int pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                   void* (*start_routine)(void*), void* arg) {
    if (!thread || !start_routine) return EINVAL;
    ensure_main_tls();
    struct pxe_pthread* th = (struct pxe_pthread*)calloc(1, sizeof(*th));
    if (!th) return ENOMEM;
    th->self = th;
    th->start = start_routine;
    th->arg = arg;
    th->retval = NULL;
    th->state = PTH_RUNNING;
    size_t stack = (attr && attr->stacksize >= PTHREAD_STACK_MIN)
                       ? attr->stacksize : PXE_PTHREAD_DEFAULT_STACK;
    int rc = pxe_thread_create_ex(&th->ktid, pthread_trampoline, th, stack, th);
    if (rc < 0) {
        free(th);
        return __pxe_errno_from_neko(rc, EAGAIN);
    }
    *thread = th;
    if (attr && attr->detachstate == PTHREAD_CREATE_DETACHED) {
        (void)pthread_detach(th);
    }
    return 0;
}

int pthread_join(pthread_t thread, void** retval) {
    if (!thread) return EINVAL;
    if (thread == current_thread()) return EDEADLK;
    for (;;) {
        int s = __atomic_load_n(&thread->state, __ATOMIC_ACQUIRE);
        if (s == PTH_FINISHED) break;
        if (s == PTH_DETACHED_RUNNING || s == PTH_DETACHED_FINISHED) return EINVAL;
        if (s == PTH_RUNNING) {
            (void)pxe_futex_wait((volatile uint32_t*)&thread->state,
                                 (uint32_t)PTH_RUNNING, 0);
            continue;
        }
        return EINVAL;
    }
    int status = 0;
    int rc = pxe_thread_join(thread->ktid, &status);
    if (rc < 0) return __pxe_errno_from_neko(rc, EINVAL);
    if (retval) *retval = thread->retval;
    free(thread);
    return 0;
}

int pthread_detach(pthread_t thread) {
    if (!thread) return EINVAL;
    for (;;) {
        int s = __atomic_load_n(&thread->state, __ATOMIC_ACQUIRE);
        if (s == PTH_RUNNING) {
            if (__atomic_compare_exchange_n(&thread->state, &s, PTH_DETACHED_RUNNING,
                                            false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                return 0;
            }
        } else if (s == PTH_FINISHED) {
            if (__atomic_compare_exchange_n(&thread->state, &s, PTH_DETACHED_FINISHED,
                                            false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                int status = 0;
                (void)pxe_thread_join(thread->ktid, &status);
                free(thread);
                return 0;
            }
        } else {
            return 0; /* already detached */
        }
    }
}

pthread_t pthread_self(void) {
    return current_thread();
}

int pthread_equal(pthread_t t1, pthread_t t2) {
    return t1 == t2;
}

/* =========================================================================
 * Thread attributes
 * ========================================================================= */

int pthread_attr_init(pthread_attr_t* attr) {
    if (!attr) return EINVAL;
    attr->detachstate = PTHREAD_CREATE_JOINABLE;
    attr->scope = PTHREAD_SCOPE_SYSTEM;
    attr->policy = 0;
    attr->stacksize = PXE_PTHREAD_DEFAULT_STACK;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t* attr) {
    (void)attr;
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t* attr, int detachstate) {
    if (!attr) return EINVAL;
    if (detachstate != PTHREAD_CREATE_JOINABLE && detachstate != PTHREAD_CREATE_DETACHED)
        return EINVAL;
    attr->detachstate = detachstate;
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t* attr, int* detachstate) {
    if (!attr || !detachstate) return EINVAL;
    *detachstate = attr->detachstate;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t* attr, size_t stacksize) {
    if (!attr) return EINVAL;
    if (stacksize < PTHREAD_STACK_MIN) return EINVAL;
    attr->stacksize = stacksize;
    return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t* attr, size_t* stacksize) {
    if (!attr || !stacksize) return EINVAL;
    *stacksize = attr->stacksize;
    return 0;
}

int pthread_attr_setscope(pthread_attr_t* attr, int scope) {
    if (!attr) return EINVAL;
    if (scope != PTHREAD_SCOPE_SYSTEM && scope != PTHREAD_SCOPE_PROCESS) return EINVAL;
    attr->scope = scope;
    return 0;
}

int pthread_attr_setschedpolicy(pthread_attr_t* attr, int policy) {
    if (!attr) return EINVAL;
    attr->policy = policy;
    return 0;
}

int pthread_attr_setguardsize(pthread_attr_t* attr, size_t guardsize) {
    (void)attr; (void)guardsize;
    return 0;
}

/* =========================================================================
 * Mutexes
 * ========================================================================= */

int pthread_mutexattr_init(pthread_mutexattr_t* attr) {
    if (!attr) return EINVAL;
    attr->type = PTHREAD_MUTEX_NORMAL;
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t* attr) {
    (void)attr;
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t* attr, int type) {
    if (!attr) return EINVAL;
    if (type != PTHREAD_MUTEX_NORMAL && type != PTHREAD_MUTEX_RECURSIVE &&
        type != PTHREAD_MUTEX_ERRORCHECK) return EINVAL;
    attr->type = type;
    return 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t* attr, int* type) {
    if (!attr || !type) return EINVAL;
    *type = attr->type;
    return 0;
}

int pthread_mutexattr_setpshared(pthread_mutexattr_t* attr, int pshared) {
    (void)attr; (void)pshared;
    return 0;
}

int pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr) {
    if (!mutex) return EINVAL;
    pxe_mutex_init(&mutex->lock);
    mutex->type = attr ? attr->type : PTHREAD_MUTEX_NORMAL;
    mutex->recursive_count = 0;
    mutex->owner = NULL;
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t* mutex) {
    (void)mutex;
    return 0;
}

int pthread_mutex_lock(pthread_mutex_t* mutex) {
    if (!mutex) return EINVAL;
    if (mutex->type == PTHREAD_MUTEX_RECURSIVE && mutex->owner == current_thread()) {
        mutex->recursive_count++;
        return 0;
    }
    if (mutex->type == PTHREAD_MUTEX_ERRORCHECK && mutex->owner == current_thread()) {
        return EDEADLK;
    }
    pxe_mutex_lock(&mutex->lock);
    mutex->owner = current_thread();
    mutex->recursive_count = 1;
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t* mutex) {
    if (!mutex) return EINVAL;
    if (mutex->type == PTHREAD_MUTEX_RECURSIVE && mutex->owner == current_thread()) {
        mutex->recursive_count++;
        return 0;
    }
    if (mutex->type == PTHREAD_MUTEX_ERRORCHECK && mutex->owner == current_thread()) {
        return EDEADLK;
    }
    if (pxe_mutex_trylock(&mutex->lock) != 0) return EBUSY;
    mutex->owner = current_thread();
    mutex->recursive_count = 1;
    return 0;
}

int pthread_mutex_timedlock(pthread_mutex_t* mutex, const struct timespec* abstime) {
    if (!mutex) return EINVAL;
    if (!abstime) return pthread_mutex_lock(mutex);
    for (;;) {
        int rc = pthread_mutex_trylock(mutex);
        if (rc != EBUSY) return rc;
        struct timespec now;
        __pxe_time_realtime(&now);
        int64_t remain_ns = (int64_t)(abstime->tv_sec - now.tv_sec) * 1000000000LL +
                            (int64_t)(abstime->tv_nsec - now.tv_nsec);
        if (remain_ns <= 0) return ETIMEDOUT;
        uint32_t state = __atomic_load_n(&mutex->lock.state, __ATOMIC_RELAXED);
        if (state != 0) {
            (void)pxe_futex_wait(&mutex->lock.state, state, (uint64_t)remain_ns);
        }
    }
}

int pthread_mutex_unlock(pthread_mutex_t* mutex) {
    if (!mutex) return EINVAL;
    if (mutex->type == PTHREAD_MUTEX_RECURSIVE) {
        if (mutex->owner != current_thread()) return EPERM;
        if (--mutex->recursive_count > 0) return 0;
        mutex->owner = NULL;
    } else if (mutex->type == PTHREAD_MUTEX_ERRORCHECK) {
        if (mutex->owner != current_thread()) return EPERM;
        mutex->owner = NULL;
        mutex->recursive_count = 0;
    }
    pxe_mutex_unlock(&mutex->lock);
    return 0;
}

/* =========================================================================
 * Condition variables
 * ========================================================================= */

int pthread_condattr_init(pthread_condattr_t* attr) {
    if (!attr) return EINVAL;
    attr->clock_id = CLOCK_REALTIME;
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t* attr) {
    (void)attr;
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t* attr, clockid_t clock_id) {
    if (!attr) return EINVAL;
    if (clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC) return EINVAL;
    attr->clock_id = (int)clock_id;
    return 0;
}

int pthread_condattr_getclock(const pthread_condattr_t* attr, clockid_t* clock_id) {
    if (!attr || !clock_id) return EINVAL;
    *clock_id = (clockid_t)attr->clock_id;
    return 0;
}

int pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr) {
    if (!cond) return EINVAL;
    pxe_cond_init(&cond->cond);
    cond->clock_id = attr ? attr->clock_id : CLOCK_REALTIME;
    return 0;
}

int pthread_cond_destroy(pthread_cond_t* cond) {
    (void)cond;
    return 0;
}

/* Release the user-space part of a mutex around a condvar wait. */
static void mutex_before_wait(pthread_mutex_t* mutex, int* saved_count) {
    *saved_count = mutex->recursive_count;
    mutex->owner = NULL;
    mutex->recursive_count = 0;
}

static void mutex_after_wait(pthread_mutex_t* mutex, int saved_count) {
    mutex->owner = current_thread();
    mutex->recursive_count = saved_count;
}

int pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex) {
    if (!cond || !mutex) return EINVAL;
    int saved = 0;
    mutex_before_wait(mutex, &saved);
    int rc = pxe_cond_wait(&cond->cond, &mutex->lock);
    mutex_after_wait(mutex, saved);
    if (rc < 0 && rc != -11) return __pxe_errno_from_neko(rc, EINVAL);
    return 0;
}

int pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex,
                           const struct timespec* abstime) {
    if (!cond || !mutex || !abstime) return EINVAL;
    struct timespec now;
    if (cond->clock_id == CLOCK_MONOTONIC) __pxe_time_monotonic(&now);
    else __pxe_time_realtime(&now);
    int64_t remain_ns = (int64_t)(abstime->tv_sec - now.tv_sec) * 1000000000LL +
                        (int64_t)(abstime->tv_nsec - now.tv_nsec);
    if (remain_ns <= 0) return ETIMEDOUT;

    int saved = 0;
    mutex_before_wait(mutex, &saved);
    int rc = pxe_cond_timedwait(&cond->cond, &mutex->lock, (uint64_t)remain_ns);
    mutex_after_wait(mutex, saved);
    if (rc == 0) return 0;
    if (rc == -110 || rc == -116) return ETIMEDOUT;
    if (rc == -11) return 0;
    return __pxe_errno_from_neko(rc, ETIMEDOUT);
}

int pthread_cond_signal(pthread_cond_t* cond) {
    if (!cond) return EINVAL;
    pxe_cond_signal(&cond->cond);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t* cond) {
    if (!cond) return EINVAL;
    pxe_cond_broadcast(&cond->cond);
    return 0;
}

/* =========================================================================
 * Once
 * ========================================================================= */

int pthread_once(pthread_once_t* once_control, void (*init_routine)(void)) {
    if (!once_control || !init_routine) return EINVAL;
    int expected = 0;
    if (__atomic_compare_exchange_n(&once_control->state, &expected, 1, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        init_routine();
        __atomic_store_n(&once_control->state, 2, __ATOMIC_RELEASE);
        (void)pxe_futex_wake((volatile uint32_t*)&once_control->state, INT_MAX);
        return 0;
    }
    while (__atomic_load_n(&once_control->state, __ATOMIC_ACQUIRE) != 2) {
        (void)pxe_futex_wait((volatile uint32_t*)&once_control->state, 1, 0);
    }
    return 0;
}

/* =========================================================================
 * Reader/writer locks
 * ========================================================================= */

int pthread_rwlockattr_init(pthread_rwlockattr_t* attr) {
    if (attr) attr->dummy = 0;
    return 0;
}

int pthread_rwlockattr_destroy(pthread_rwlockattr_t* attr) {
    (void)attr;
    return 0;
}

int pthread_rwlock_init(pthread_rwlock_t* rwlock, const pthread_rwlockattr_t* attr) {
    (void)attr;
    if (!rwlock) return EINVAL;
    pthread_mutex_init(&rwlock->lock, NULL);
    pthread_cond_init(&rwlock->readers, NULL);
    pthread_cond_init(&rwlock->writers, NULL);
    rwlock->readers_count = 0;
    rwlock->writers_waiting = 0;
    rwlock->writer_active = 0;
    return 0;
}

int pthread_rwlock_destroy(pthread_rwlock_t* rwlock) {
    (void)rwlock;
    return 0;
}

int pthread_rwlock_rdlock(pthread_rwlock_t* rwlock) {
    if (!rwlock) return EINVAL;
    pthread_mutex_lock(&rwlock->lock);
    while (rwlock->writer_active || rwlock->writers_waiting > 0) {
        pthread_cond_wait(&rwlock->readers, &rwlock->lock);
    }
    rwlock->readers_count++;
    pthread_mutex_unlock(&rwlock->lock);
    return 0;
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t* rwlock) {
    if (!rwlock) return EINVAL;
    pthread_mutex_lock(&rwlock->lock);
    if (rwlock->writer_active || rwlock->writers_waiting > 0) {
        pthread_mutex_unlock(&rwlock->lock);
        return EBUSY;
    }
    rwlock->readers_count++;
    pthread_mutex_unlock(&rwlock->lock);
    return 0;
}

int pthread_rwlock_wrlock(pthread_rwlock_t* rwlock) {
    if (!rwlock) return EINVAL;
    pthread_mutex_lock(&rwlock->lock);
    rwlock->writers_waiting++;
    while (rwlock->writer_active || rwlock->readers_count > 0) {
        pthread_cond_wait(&rwlock->writers, &rwlock->lock);
    }
    rwlock->writers_waiting--;
    rwlock->writer_active = 1;
    pthread_mutex_unlock(&rwlock->lock);
    return 0;
}

int pthread_rwlock_trywrlock(pthread_rwlock_t* rwlock) {
    if (!rwlock) return EINVAL;
    pthread_mutex_lock(&rwlock->lock);
    if (rwlock->writer_active || rwlock->readers_count > 0) {
        pthread_mutex_unlock(&rwlock->lock);
        return EBUSY;
    }
    rwlock->writer_active = 1;
    pthread_mutex_unlock(&rwlock->lock);
    return 0;
}

int pthread_rwlock_unlock(pthread_rwlock_t* rwlock) {
    if (!rwlock) return EINVAL;
    pthread_mutex_lock(&rwlock->lock);
    if (rwlock->writer_active) {
        rwlock->writer_active = 0;
        pthread_cond_broadcast(&rwlock->readers);
        if (rwlock->writers_waiting > 0) pthread_cond_signal(&rwlock->writers);
    } else if (rwlock->readers_count > 0) {
        rwlock->readers_count--;
        if (rwlock->readers_count == 0 && rwlock->writers_waiting > 0) {
            pthread_cond_signal(&rwlock->writers);
        }
    } else {
        pthread_mutex_unlock(&rwlock->lock);
        return EPERM;
    }
    pthread_mutex_unlock(&rwlock->lock);
    return 0;
}
