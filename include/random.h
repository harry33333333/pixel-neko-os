#ifndef _RANDOM_H
#define _RANDOM_H

#include <stdint.h>
#include <stddef.h>

/*
 * Kernel CSPRNG (Phase 0).
 *
 * The pool is seeded from architectural randomness (RDRAND/RDSEED when
 * available), TSC jitter, CPUID and periodic event timestamps, then expanded
 * with a ChaCha20 stream whose key is continuously re-hashed with SHA-256.
 * All callers share one pool; random_bytes() may be called from IRQ context.
 */
void random_init(void);
void random_add_entropy(const void* data, size_t len);
void random_bytes(void* out, size_t len);
uint32_t random_u32(void);
uint64_t random_u64(void);
int random_has_hardware_source(void);

#endif /* _RANDOM_H */
