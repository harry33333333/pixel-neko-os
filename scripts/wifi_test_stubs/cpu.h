#ifndef _WIFI_TEST_STUB_CPU_H
#define _WIFI_TEST_STUB_CPU_H
#include <stdint.h>
extern uint64_t host_monotonic_ns;
static inline uint64_t cpu_monotonic_ns(void) { return host_monotonic_ns; }
#endif
