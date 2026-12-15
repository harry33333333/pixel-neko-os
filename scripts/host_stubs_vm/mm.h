#ifndef _HOST_STUB_MM_H
#define _HOST_STUB_MM_H
#include <stdint.h>
#define PAGE_SIZE 4096ULL
#define PAGE_MASK (~(uint64_t)0xFFF)
typedef uint64_t phys_addr_t;
typedef uint64_t virt_addr_t;
#endif
