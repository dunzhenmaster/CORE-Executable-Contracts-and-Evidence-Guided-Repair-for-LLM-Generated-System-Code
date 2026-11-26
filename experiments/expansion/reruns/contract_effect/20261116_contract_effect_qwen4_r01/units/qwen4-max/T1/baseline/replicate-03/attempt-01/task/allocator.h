#ifndef ALLOCATOR_H
#define ALLOCATOR_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void allocator_init(void *pool, size_t pool_bytes);

void *allocator_malloc(size_t size);

void *allocator_aligned_alloc(size_t alignment, size_t size);

void allocator_free(void *ptr);

void *allocator_realloc(void *ptr, size_t new_size);

#ifdef __cplusplus
}
#endif

#endif
