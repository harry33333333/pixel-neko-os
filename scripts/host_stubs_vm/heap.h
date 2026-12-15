#ifndef _HOST_STUB_HEAP_H
#define _HOST_STUB_HEAP_H
#include <stddef.h>
void* kmalloc(size_t size);
void* kzalloc(size_t size);
void kfree(void* ptr);
#endif
