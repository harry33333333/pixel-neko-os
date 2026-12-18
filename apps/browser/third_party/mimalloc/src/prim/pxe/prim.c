/* ----------------------------------------------------------------------------
Copyright (c) 2018-2026, Microsoft Research, Daan Leijen
This is free software; you can redistribute it and/or modify it under the
terms of the MIT license. A copy of the license can be found in the file
"LICENSE" at the root of this distribution.
-----------------------------------------------------------------------------*/

/* ----------------------------------------------------------------------------
Pixel Neko OS PXE primitive backend for mimalloc v3.7.2 (Neko local addition).

Selected by `-DMI_PXE=1` from src/prim/prim.c.  Only PXE Ring 3 syscalls and
POSIX-pthread entry points from the PXE POSIX libc are used:

  - anonymous memory: pxe_vm_map_ex / pxe_vm_unmap / pxe_vm_protect
    (VM_MAP / VM_UNMAP / VM_PROTECT; lazy zero pages, page granular)
  - pxe_sys_query_meminfo() for process/system memory stats
  - pxe_getrandom() for the process key and PRNG seed
  - pxe_sleep_us() for thread yield
  - pthread keys for the per-thread theap slots (MI_TLS_MODEL_PTHREADS)
  - pthread_self() in the process-attach constructor to install the main
    thread's %fs base before mimalloc reads the thread pointer (%fs:0)

PXE has no madvise(), and VM_PROTECT does not release physical pages.  A
mimalloc purge therefore decommits through VM_UNMAP followed by VM_MAP at the
same address: the kernel frees the resident pages and the new mapping faults in
fresh zero pages.  mimalloc is told `needs_recommit=true`, so the slices are
re-committed via VM_PROTECT before reuse.  VM_MAP does not accept PROT_NONE,
so reservations are mapped readable/writable from the start (PXE pages are only
backed physically when touched) and `commit` is a VM_PROTECT.
----------------------------------------------------------------------------- */

#include "mimalloc.h"
#include "mimalloc/prim/prim.h"
#include "mimalloc/prim/prim-tls.h"
#include "mimalloc/prim/os.h"
#include "mimalloc/util/libc.h"
#include "mimalloc/heap/process.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <unistd.h>

#include <pxe/mem.h>
#include <pxe/sys.h>
#include <pxe/thread.h>

#define MI_PXE_DEFAULT_PAGE_SIZE  ((size_t)4096)
#define MI_PXE_VIRTUAL_ADDRESS_BITS (size_t)46   /* NEKO_VM_ARENA_END = 2^46 */

/* ----------------------------------------------------------------------------
VM helpers.  The spin lock serializes mimalloc's VM_MAP/VM_UNMAP/VM_PROTECT
calls so that the unmap+remap in `_mi_prim_decommit` cannot race another
mimalloc mapping into the released address range.  It never calls into libc or
the allocator, so it is safe to take very early (during process init).
----------------------------------------------------------------------------- */

static volatile int mi_pxe_vm_lock_word = 0;

static inline void mi_pxe_vm_acquire(void) {
  while (__atomic_exchange_n(&mi_pxe_vm_lock_word, 1, __ATOMIC_ACQUIRE) != 0) {
    __asm__ volatile("pause" ::: "memory");
  }
}

static inline void mi_pxe_vm_release(void) {
  __atomic_store_n(&mi_pxe_vm_lock_word, 0, __ATOMIC_RELEASE);
}

static inline int mi_pxe_err(int rc) {
  return (rc < 0 ? -rc : 0);
}

/* PXE VM_MAP rejects PROT_NONE (the kernel requires a non-zero protection).
 * Pages are lazily backed, so mapping a reservation readable/writable costs
 * no physical memory. */
static int mi_pxe_map(void* hint, size_t size, uint32_t prot, void** out) {
  if (size == 0 || out == NULL) return -EINVAL;
  if (prot == PXE_PROT_NONE) prot = PXE_PROT_READ | PXE_PROT_WRITE;
  return pxe_vm_map_ex(hint, size, prot, out);
}

/* ----------------------------------------------------------------------------
OS memory configuration
----------------------------------------------------------------------------- */

void _mi_prim_mem_init(mi_os_mem_config_t* config) {
  size_t page_size = MI_PXE_DEFAULT_PAGE_SIZE;
  pxe_meminfo_t info;
  if (pxe_sys_query_meminfo(&info) == 0 && info.page_size >= 4096 &&
      (info.page_size & (info.page_size - 1)) == 0) {
    page_size = (size_t)info.page_size;
  }
  config->page_size = page_size;
  config->large_page_size = 0;
  config->alloc_granularity = page_size;
  config->virtual_address_bits = MI_PXE_VIRTUAL_ADDRESS_BITS;
  config->has_overcommit = true;          /* VM_MAP is lazy/overcommitted */
  config->has_partial_free = true;        /* VM_UNMAP splits regions */
  config->has_virtual_reserve = true;     /* mappings are zero-filled on demand */
  config->has_reset = false;              /* reset cannot drop pages here */
  config->has_aligned_alloc = false;
  config->has_transparent_huge_pages = false;
  config->has_memtag = false;
  config->has_pac = false;
}

/* ----------------------------------------------------------------------------
Alloc / free / commit / decommit / protect
----------------------------------------------------------------------------- */

int _mi_prim_alloc(void* hint_addr, size_t size, size_t try_alignment,
                   bool commit, bool allow_large, bool* is_large, bool* is_zero,
                   void** addr) {
  MI_UNUSED(try_alignment);  /* VM_MAP honours a page-aligned hint when free */
  MI_UNUSED(allow_large);
  if (is_large != NULL) *is_large = false;
  if (is_zero != NULL) *is_zero = true;
  if (addr == NULL) return EINVAL;
  *addr = NULL;
  if (size == 0) return EINVAL;

  const uint32_t prot = commit ? (PXE_PROT_READ | PXE_PROT_WRITE) : PXE_PROT_NONE;
  void* out = NULL;
  mi_pxe_vm_acquire();
  int rc = mi_pxe_map(hint_addr, size, prot, &out);
  mi_pxe_vm_release();
  if (rc < 0) return mi_pxe_err(rc);
  *addr = out;
  return 0;
}

int _mi_prim_free(void* addr, size_t size) {
  if (addr == NULL || size == 0) return 0;
  mi_pxe_vm_acquire();
  int rc = pxe_vm_unmap(addr, size);
  mi_pxe_vm_release();
  return mi_pxe_err(rc);
}

int _mi_prim_commit(void* start, size_t size, bool* is_zero) {
  /* mprotect-like: the pages may contain stale data, so not zero. */
  if (is_zero != NULL) *is_zero = false;
  if (start == NULL || size == 0) return 0;
  mi_pxe_vm_acquire();
  int rc = pxe_vm_protect(start, size, PXE_PROT_READ | PXE_PROT_WRITE);
  mi_pxe_vm_release();
  return mi_pxe_err(rc);
}

int _mi_prim_decommit(void* start, size_t size, bool* needs_recommit) {
  if (needs_recommit != NULL) *needs_recommit = true;
  if (start == NULL || size == 0) return 0;

  mi_pxe_vm_acquire();
  int rc = pxe_vm_unmap(start, size);
  if (rc == 0) {
    /* Remap the same range so mimalloc can keep using its arena addresses.
     * With the VM lock held, only code that bypasses the PXE posix mmap
     * wrapper from another thread could take the hole; undo that and retry. */
    for (int attempt = 0; attempt < 64; ++attempt) {
      void* out = NULL;
      int mrc = pxe_vm_map_ex(start, size, PXE_PROT_READ | PXE_PROT_WRITE, &out);
      if (mrc < 0) { rc = mrc; break; }
      if (out == start) { rc = 0; break; }
      (void)pxe_vm_unmap(out, size);
      rc = -ENOMEM;
      __asm__ volatile("pause" ::: "memory");
    }
  }
  mi_pxe_vm_release();
  return mi_pxe_err(rc);
}

int _mi_prim_reset(void* start, size_t size, bool eager) {
  /* Releasing pages while keeping the mapping accessible is not supported by
   * the PXE kernel ABI.  Purging uses `_mi_prim_decommit` (purge_decommits is
   * enabled by default), so this path only matters if purge_decommits is
   * turned off or for singleton-page reset; it is a no-op. */
  MI_UNUSED(start); MI_UNUSED(size); MI_UNUSED(eager);
  return 0;
}

static uint32_t mi_pxe_prot_from(mi_protect_t protect) {
  switch (protect) {
    case MI_PROTECT_READWRITE: return PXE_PROT_READ | PXE_PROT_WRITE;
    case MI_PROTECT_READ:      return PXE_PROT_READ;
    case MI_PROTECT_READ_SEALED: return PXE_PROT_READ;  /* no sealing on PXE */
    case MI_PROTECT_NONE:
    default:                   return PXE_PROT_NONE;
  }
}

int _mi_prim_protect(void* addr, size_t size, mi_protect_t protect) {
  if (addr == NULL || size == 0) return 0;
  mi_pxe_vm_acquire();
  int rc = pxe_vm_protect(addr, size, mi_pxe_prot_from(protect));
  mi_pxe_vm_release();
  return mi_pxe_err(rc);
}

int _mi_prim_guard(void* start, size_t size, bool set_guard, bool is_committed) {
  if (start == NULL || size == 0) return 0;
  if (set_guard) {
    return _mi_prim_protect(start, size, MI_PROTECT_NONE);
  }
  else if (is_committed) {
    return _mi_prim_protect(start, size, MI_PROTECT_READWRITE);
  }
  return 0;  /* stays inaccessible until committed */
}

int _mi_prim_alloc_huge_os_pages(void* hint_addr, size_t size, int numa_node,
                                 bool* is_zero, void** addr) {
  MI_UNUSED(hint_addr); MI_UNUSED(size); MI_UNUSED(numa_node);
  if (is_zero != NULL) *is_zero = false;
  if (addr != NULL) *addr = NULL;
  return ENOMEM;
}

size_t _mi_prim_numa_node(void) {
  return 0;
}

size_t _mi_prim_numa_node_count(void) {
  return 1;
}

/* ----------------------------------------------------------------------------
Clock / process info
----------------------------------------------------------------------------- */

mi_msecs_t _mi_prim_clock_now(void) {
  return (mi_msecs_t)(pxe_get_time_ns() / 1000000ULL);
}

void _mi_prim_process_info(mi_process_info_t* pinfo) {
  if (pinfo == NULL) return;
  pxe_meminfo_t info;
  if (pxe_sys_query_meminfo(&info) == 0) {
    pinfo->current_rss = (size_t)info.process_used_bytes;
    if (pinfo->peak_rss < pinfo->current_rss) {
      pinfo->peak_rss = pinfo->current_rss;
    }
  }
}

/* ----------------------------------------------------------------------------
Output / environment / randomness
----------------------------------------------------------------------------- */

void _mi_prim_out_stderr(const char* msg) {
  if (msg == NULL) return;
  size_t len = _mi_strlen(msg);
  while (len > 0) {
    ssize_t n = write(2, msg, len);
    if (n <= 0) break;
    msg += (size_t)n;
    len -= (size_t)n;
  }
}

extern char** environ;

int _mi_prim_getenv(const char* name, char* result, size_t result_size) {
  return _mi_prim_getenv_by_visit(name, result, result_size);
}

bool _mi_prim_env_visit(mi_env_visit_fun* visit, void* arg) {
  char** env = environ;
  if (env == NULL) return false;
  for (int i = 0; i < 10000 && env[i] != NULL; i++) {
    visit(env[i], arg);
  }
  return true;
}

bool _mi_prim_random_buf(void* buf, size_t buf_len) {
  if (buf == NULL || buf_len == 0) return true;
  if (buf_len > (size_t)INT_MAX) return false;
  int rc = pxe_getrandom(buf, buf_len);
  return (rc == (int)buf_len);
}

/* Pixel Neko OS PXE has no path resolution and picolibc 1.8.10 in the PXE
 * build does not provide realpath().  mimalloc references it unconditionally
 * from mi_realpath() (alloc.c), so provide the minimal contract needed by
 * that API: copy the caller's path into the caller-supplied buffer.  Relative
 * paths are not resolved (PXE has a single root and no getcwd/chdir). */
char* realpath(const char* path, char* resolved_path) {
  if (path == NULL) { errno = EINVAL; return NULL; }
  if (resolved_path == NULL) { errno = ENOSYS; return NULL; }
  size_t len = _mi_strlen(path);
  if (len >= 4096) { errno = ENAMETOOLONG; return NULL; }
  for (size_t i = 0; i <= len; i++) resolved_path[i] = path[i];
  return resolved_path;
}

/* ----------------------------------------------------------------------------
Threads: pthread keys for thread init/done, same scheme as unix/prim.c.
MI_TLS_MODEL_PTHREADS keeps the mimalloc thread-local theap slots in pthread
keys as well; %fs points at the current `struct pxe_pthread` (id at %fs:0).
----------------------------------------------------------------------------- */

#if MI_USE_PTHREADS

static _Atomic(pthread_key_t) mi_pxe_heap_default_key = MI_ATOMIC_VAR_INIT(MI_PTHREAD_KEY_INVALID);

static void mi_pxe_pthread_done(void* value) {
  if (value != NULL) {
    _mi_thread_done(mi_ptr_signed_from_ptr(mi_theap_t, value));
  }
}

void _mi_prim_thread_init_auto_done(void) {
  pthread_key_t key;
  if (pthread_key_create(&key, &mi_pxe_pthread_done) == 0) {
    mi_atomic_store_release(&mi_pxe_heap_default_key, key);
  }
}

void _mi_prim_thread_done_auto_done(void) {
  pthread_key_t key = mi_atomic_exchange_relaxed(&mi_pxe_heap_default_key, MI_PTHREAD_KEY_INVALID);
  if (key != MI_PTHREAD_KEY_INVALID) {
    pthread_key_delete(key);
  }
}

void _mi_prim_thread_associate_default_theap(mi_ptr_signed(mi_theap_t) theap) {
  pthread_key_t key = mi_atomic_load_relaxed(&mi_pxe_heap_default_key);
  if (key != MI_PTHREAD_KEY_INVALID) {
    pthread_setspecific(key, mi_ptr_signed_as_ptr(void, theap));
  }
}

#else

void _mi_prim_thread_init_auto_done(void) { }
void _mi_prim_thread_done_auto_done(void) { }
void _mi_prim_thread_associate_default_theap(mi_ptr_signed(mi_theap_t) theap) { MI_UNUSED(theap); }

#endif

void _mi_prim_thread_init(void) {
  /* nothing: MI_TLS_MODEL_PTHREADS uses pthread keys that are created lazily */
}

bool _mi_prim_thread_is_in_threadpool(void) {
  return false;
}

void _mi_prim_thread_yield(void) {
  pxe_sleep_us(1);
}

bool _mi_prim_process_is_killed(void) {
  return false;
}
