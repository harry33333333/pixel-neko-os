#ifndef _HOST_STUB_PROCESS_H
#define _HOST_STUB_PROCESS_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "spinlock.h"
typedef struct vm_region vm_region_t;
typedef struct process {
    void* pml4;
    uint8_t exec_ring;
    spinlock_t lock;
    uint64_t mem_pages_used;
    struct vm_region* vm_regions;
    uint32_t vm_region_count;
} process_t;
#endif
