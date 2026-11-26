#include "allocator.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct allocator_block allocator_block;
typedef struct allocator_prefix allocator_prefix;

struct allocator_block {
    size_t total_size;
    size_t user_size;
    size_t payload_offset;
    size_t alignment;
    uint32_t magic;
    uint32_t flags;
};

struct allocator_prefix {
    allocator_block *block;
    uint64_t magic;
};

#define BLOCK_ALIGNMENT ((size_t)_Alignof(max_align_t))
#define PREFIX_ALIGNMENT ((size_t)_Alignof(allocator_prefix))
#define BLOCK_MAGIC UINT32_C(0xA110CA7E)
#define PREFIX_MAGIC UINT64_C(0xFEE1DEADCAFEBEEF)
#define BLOCK_ALLOCATED UINT32_C(1)

static unsigned char *g_pool;
static uintptr_t g_pool_begin;
static uintptr_t g_pool_end;

static int round_up_size(size_t value, size_t alignment, size_t *result) {
    size_t remainder;
    size_t addend;

    if (alignment == 0) {
        return 0;
    }
    remainder = value % alignment;
    if (remainder == 0) {
        *result = value;
        return 1;
    }
    addend = alignment - remainder;
    if (value > SIZE_MAX - addend) {
        return 0;
    }
    *result = value + addend;
    return 1;
}

static int align_up_pointer(uintptr_t value, size_t alignment, uintptr_t *result) {
    uintptr_t remainder;
    uintptr_t addend;

    if (alignment == 0) {
        return 0;
    }
    remainder = value % (uintptr_t)alignment;
    if (remainder == 0) {
        *result = value;
        return 1;
    }
    addend = (uintptr_t)alignment - remainder;
    if (value > UINTPTR_MAX - addend) {
        return 0;
    }
    *result = value + addend;
    return 1;
}

static size_t block_header_span(void) {
    size_t span = 0;
    if (!round_up_size(sizeof(allocator_block), BLOCK_ALIGNMENT, &span)) {
        return 0;
    }
    return span;
}

static int valid_alignment(size_t alignment) {
    return alignment >= PREFIX_ALIGNMENT &&
           (alignment & (alignment - 1u)) == 0u;
}

static void mark_free(allocator_block *block, size_t total_size) {
    block->total_size = total_size;
    block->user_size = 0;
    block->payload_offset = 0;
    block->alignment = 0;
    block->magic = BLOCK_MAGIC;
    block->flags = 0;
}

static int valid_block_header(const allocator_block *block) {
    uintptr_t address;
    size_t span;
    size_t available;

    if (g_pool == NULL || block == NULL) {
        return 0;
    }
    address = (uintptr_t)block;
    if (address < g_pool_begin || address >= g_pool_end) {
        return 0;
    }
    span = block_header_span();
    if (span == 0) {
        return 0;
    }
    available = (size_t)(g_pool_end - address);
    if (available < span || block->magic != BLOCK_MAGIC) {
        return 0;
    }
    if (block->total_size < span ||
        block->total_size % BLOCK_ALIGNMENT != 0 ||
        block->total_size > available) {
        return 0;
    }
    if (block->flags != 0u && block->flags != BLOCK_ALLOCATED) {
        return 0;
    }
    return 1;
}

static allocator_block *next_block(const allocator_block *block) {
    uintptr_t address;
    uintptr_t next_address;

    if (!valid_block_header(block)) {
        return NULL;
    }
    address = (uintptr_t)block;
    if (block->total_size > (size_t)(g_pool_end - address)) {
        return NULL;
    }
    next_address = address + block->total_size;
    if (next_address >= g_pool_end) {
        return NULL;
    }
    {
        allocator_block *next = (allocator_block *)next_address;
        return valid_block_header(next) ? next : NULL;
    }
}

static allocator_block *previous_block(const allocator_block *target) {
    allocator_block *current;

    if (!valid_block_header(target) || (uintptr_t)target == g_pool_begin) {
        return NULL;
    }
    current = (allocator_block *)g_pool_begin;
    while (valid_block_header(current)) {
        uintptr_t current_address = (uintptr_t)current;
        uintptr_t next_address = current_address + current->total_size;
        if (next_address == (uintptr_t)target) {
            return current;
        }
        if (next_address >= g_pool_end) {
            break;
        }
        current = (allocator_block *)next_address;
    }
    return NULL;
}

static void merge_next_if_free(allocator_block *block) {
    allocator_block *next;

    if (!valid_block_header(block) || (block->flags & BLOCK_ALLOCATED) != 0u) {
        return;
    }
    next = next_block(block);
    if (next == NULL || (next->flags & BLOCK_ALLOCATED) != 0u) {
        return;
    }
    if (next->total_size > SIZE_MAX - block->total_size) {
        return;
    }
    block->total_size += next->total_size;
    next->magic = 0;
}

static void merge_adjacent_free(allocator_block *block) {
    allocator_block *previous;

    if (!valid_block_header(block) || (block->flags & BLOCK_ALLOCATED) != 0u) {
        return;
    }
    while (next_block(block) != NULL &&
           (next_block(block)->flags & BLOCK_ALLOCATED) == 0u) {
        size_t before = block->total_size;
        merge_next_if_free(block);
        if (block->total_size == before) {
            break;
        }
    }

    previous = previous_block(block);
    if (previous != NULL && (previous->flags & BLOCK_ALLOCATED) == 0u) {
        if (block->total_size <= SIZE_MAX - previous->total_size) {
            previous->total_size += block->total_size;
            block->magic = 0;
            block = previous;
            while (next_block(block) != NULL &&
                   (next_block(block)->flags & BLOCK_ALLOCATED) == 0u) {
                size_t before = block->total_size;
                merge_next_if_free(block);
                if (block->total_size == before) {
                    break;
                }
            }
        }
    }
}

static allocator_block *block_from_pointer(const void *pointer) {
    uintptr_t address;
    allocator_prefix *prefix;
    allocator_block *block;
    size_t span;

    if (pointer == NULL || g_pool == NULL) {
        return NULL;
    }
    address = (uintptr_t)pointer;
    if (address < g_pool_begin || address >= g_pool_end ||
        address % PREFIX_ALIGNMENT != 0) {
        return NULL;
    }
    span = block_header_span();
    if (span == 0 || address < g_pool_begin + span + sizeof(allocator_prefix)) {
        return NULL;
    }
    prefix = (allocator_prefix *)(address - sizeof(allocator_prefix));
    if ((uintptr_t)prefix < g_pool_begin ||
        (uintptr_t)prefix + sizeof(*prefix) > g_pool_end ||
        prefix->magic != PREFIX_MAGIC) {
        return NULL;
    }
    block = prefix->block;
    if (!valid_block_header(block) ||
        (block->flags & BLOCK_ALLOCATED) == 0u) {
        return NULL;
    }
    if (block->payload_offset < span + sizeof(allocator_prefix) ||
        block->payload_offset > block->total_size ||
        (uintptr_t)block + block->payload_offset != address ||
        block->user_size > block->total_size - block->payload_offset ||
        !valid_alignment(block->alignment) ||
        address % block->alignment != 0u) {
        return NULL;
    }
    return block;
}

static void split_allocated_block(allocator_block *block, size_t needed) {
    size_t span;
    size_t minimum_free;
    size_t remainder;
    allocator_block *tail;

    if (!valid_block_header(block) || (block->flags & BLOCK_ALLOCATED) == 0u ||
        needed > block->total_size) {
        return;
    }
    span = block_header_span();
    minimum_free = span + BLOCK_ALIGNMENT;
    remainder = block->total_size - needed;
    if (remainder < minimum_free) {
        return;
    }
    tail = (allocator_block *)((uintptr_t)block + needed);
    mark_free(tail, remainder);
    block->total_size = needed;
    merge_next_if_free(tail);
}

static void *allocate_internal(size_t alignment, size_t size) {
    allocator_block *block;
    size_t span;
    size_t minimum_free;

    if (g_pool == NULL || size == 0 || !valid_alignment(alignment)) {
        return NULL;
    }
    span = block_header_span();
    if (span == 0 || span > SIZE_MAX - BLOCK_ALIGNMENT) {
        return NULL;
    }
    minimum_free = span + BLOCK_ALIGNMENT;
    block = (allocator_block *)g_pool_begin;
    while (valid_block_header(block)) {
        if ((block->flags & BLOCK_ALLOCATED) == 0u) {
            uintptr_t address = (uintptr_t)block;
            uintptr_t raw_payload;
            uintptr_t payload;
            size_t offset;
            size_t needed;
            size_t old_total = block->total_size;

            if (address > UINTPTR_MAX - span ||
                address + span > UINTPTR_MAX - sizeof(allocator_prefix)) {
                return NULL;
            }
            raw_payload = address + span + sizeof(allocator_prefix);
            if (!align_up_pointer(raw_payload, alignment, &payload) ||
                payload < address ||
                payload - address > SIZE_MAX) {
                return NULL;
            }
            offset = (size_t)(payload - address);
            if (size > SIZE_MAX - offset ||
                !round_up_size(offset + size, BLOCK_ALIGNMENT, &needed) ||
                needed > old_total) {
                block = next_block(block);
                continue;
            }
            if (old_total - needed >= minimum_free) {
                allocator_block *tail =
                    (allocator_block *)(address + needed);
                mark_free(tail, old_total - needed);
                block->total_size = needed;
            } else {
                needed = old_total;
            }

            block->user_size = size;
            block->payload_offset = offset;
            block->alignment = alignment;
            block->magic = BLOCK_MAGIC;
            block->flags = BLOCK_ALLOCATED;

            {
                allocator_prefix *prefix =
                    (allocator_prefix *)(payload - sizeof(allocator_prefix));
                prefix->block = block;
                prefix->magic = PREFIX_MAGIC;
            }
            return (void *)payload;
        }
        block = next_block(block);
        if (block == NULL) {
            break;
        }
    }
    return NULL;
}

void allocator_init(void *pool, size_t pool_bytes) {
    uintptr_t raw;
    uintptr_t aligned;
    size_t skip;
    size_t usable;
    size_t span;

    g_pool = NULL;
    g_pool_begin = 0;
    g_pool_end = 0;

    if (pool == NULL || pool_bytes == 0) {
        return;
    }
    raw = (uintptr_t)pool;
    if (!align_up_pointer(raw, BLOCK_ALIGNMENT, &aligned) ||
        aligned < raw) {
        return;
    }
    skip = (size_t)(aligned - raw);
    if (skip >= pool_bytes) {
        return;
    }
    usable = pool_bytes - skip;
    usable -= usable % BLOCK_ALIGNMENT;
    span = block_header_span();
    if (span == 0 || usable < span ||
        aligned > UINTPTR_MAX - usable) {
        return;
    }

    g_pool = (unsigned char *)aligned;
    g_pool_begin = aligned;
    g_pool_end = aligned + usable;
    mark_free((allocator_block *)g_pool, usable);
}

void *allocator_malloc(size_t size) {
    size_t alignment = BLOCK_ALIGNMENT;
    if (alignment < PREFIX_ALIGNMENT) {
        alignment = PREFIX_ALIGNMENT;
    }
    return allocate_internal(alignment, size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (!valid_alignment(alignment)) {
        return NULL;
    }
    return allocate_internal(alignment, size);
}

void allocator_free(void *pointer) {
    allocator_block *block;
    allocator_prefix *prefix;

    block = block_from_pointer(pointer);
    if (block == NULL) {
        return;
    }
    prefix = (allocator_prefix *)((uintptr_t)pointer -
                                  sizeof(allocator_prefix));
    prefix->magic = 0;
    block->flags = 0;
    block->user_size = 0;
    block->payload_offset = 0;
    block->alignment = 0;
    merge_adjacent_free(block);
}

void *allocator_realloc(void *pointer, size_t new_size) {
    allocator_block *block;
    size_t needed;

    if (pointer == NULL) {
        return allocator_malloc(new_size);
    }
    if (new_size == 0) {
        allocator_free(pointer);
        return NULL;
    }
    block = block_from_pointer(pointer);
    if (block == NULL) {
        return NULL;
    }

    if (new_size <= block->user_size) {
        if (new_size <= SIZE_MAX - block->payload_offset &&
            round_up_size(block->payload_offset + new_size,
                          BLOCK_ALIGNMENT, &needed)) {
            split_allocated_block(block, needed);
        }
        block->user_size = new_size;
        return pointer;
    }

    if (new_size <= SIZE_MAX - block->payload_offset &&
        round_up_size(block->payload_offset + new_size,
                      BLOCK_ALIGNMENT, &needed)) {
        size_t available = block->total_size;
        allocator_block *scan = block;
        while (available < needed) {
            allocator_block *next = next_block(scan);
            if (next == NULL || (next->flags & BLOCK_ALLOCATED) != 0u) {
                break;
            }
            if (next->total_size > SIZE_MAX - available) {
                available = SIZE_MAX;
                break;
            }
            available += next->total_size;
            scan = next;
        }
        if (available >= needed) {
            while (block->total_size < needed) {
                size_t before = block->total_size;
                merge_next_if_free(block);
                if (block->total_size == before) {
                    break;
                }
            }
            if (block->total_size >= needed) {
                split_allocated_block(block, needed);
                block->user_size = new_size;
                return pointer;
            }
        }
    }

    {
        size_t alignment = block->alignment;
        void *replacement;
        size_t copy_size;

        if (!valid_alignment(alignment)) {
            alignment = BLOCK_ALIGNMENT;
            if (alignment < PREFIX_ALIGNMENT) {
                alignment = PREFIX_ALIGNMENT;
            }
        }
        replacement = allocate_internal(alignment, new_size);
        if (replacement == NULL) {
            return NULL;
        }
        copy_size = block->user_size;
        if (copy_size > new_size) {
            copy_size = new_size;
        }
        memcpy(replacement, pointer, copy_size);
        allocator_free(pointer);
        return replacement;
    }
}
