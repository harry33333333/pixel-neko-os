#ifndef _WIFI_TEST_STUB_SPINLOCK_H
#define _WIFI_TEST_STUB_SPINLOCK_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
typedef struct { volatile uint32_t next_ticket, now_serving; } spinlock_t;
#define SPINLOCK_INIT { 0u, 0u }
static inline uint64_t spin_lock_irqsave(spinlock_t* l) { (void)l; return 0; }
static inline void spin_unlock_irqrestore(spinlock_t* l, uint64_t f) { (void)l; (void)f; }
static inline void spin_lock_init(spinlock_t* l) { l->next_ticket = l->now_serving = 0; }
#endif
