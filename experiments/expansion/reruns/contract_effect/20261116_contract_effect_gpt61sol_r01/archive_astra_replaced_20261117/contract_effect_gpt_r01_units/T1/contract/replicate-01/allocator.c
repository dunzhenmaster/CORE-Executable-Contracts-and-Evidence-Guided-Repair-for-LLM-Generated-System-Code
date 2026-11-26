#include "allocator.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PTR_ALIGN ((size_t)sizeof(void *))
#define PREFIX_MAGIC ((uintptr_t)0xC0DEFACEu)

typedef struct allocator_block allocator_block;
typedef struct allocator_prefix allocator_prefix;

struct allocator_prefix {
    uintptr_t magic;
    allocator_block *block;
};

struct allocator_block {
    size_t span;        /* bytes from this header through the next block */
    size_t user_size;   /* requested payload size, when allocated */
    size_t data_offset; /* offset from the header to the returned pointer */
    int free;
    allocator_block *prev;
    allocator_block *next;
};

static unsigned char *g_pool_start;
static unsigned char *g_pool_end;
static allocator_block *g_head;

static int add_uintptr(uintptr_t value, size_t amount, uintptr_t *out)
{
    if ((uintmax_t)amount > (uintmax_t)UINTPTR_MAX - (uintmax_t)value) {
        return 0;
    }
    *out = value + (uintptr_t)amount;
    return 1;
}

static int align_up_uintptr(uintptr_t value, size_t alignment, uintptr_t *out)
{
    uintptr_t mask;

    if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return 0;
    }
    if ((uintmax_t)alignment > (uintmax_t)UINTPTR_MAX) {
        return 0;
    }
    mask = (uintptr_t)alignment - 1u;
    if (value > UINTPTR_MAX - mask) {
        return 0;
    }
    *out = (value + mask) & ~mask;
    return 1;
}

static size_t min_split_bytes(void)
{
    size_t result = sizeof(allocator_block) + sizeof(allocator_prefix);

    if (result > SIZE_MAX - PTR_ALIGN) {
        return SIZE_MAX;
    }
    return result + PTR_ALIGN;
}

static int blocks_adjacent(const allocator_block *first,
                           const allocator_block *second)
{
    uintptr_t end;

    return first != NULL && second != NULL &&
           add_uintptr((uintptr_t)first, first->span, &end) &&
           end == (uintptr_t)second;
}

static void merge_next(allocator_block *block)
{
    allocator_block *next;

    if (block == NULL || !block->free) {
        return;
    }
    next = block->next;
    if (next == NULL || !next->free || !blocks_adjacent(block, next)) {
        return;
    }
    if (block->span > SIZE_MAX - next->span) {
        return;
    }

    block->span += next->span;
    block->next = next->next;
    if (block->next != NULL) {
        block->next->prev = block;
    }
}

static int layout_for(const allocator_block *block,
                      size_t alignment,
                      size_t size,
                      size_t *data_offset,
                      size_t *allocated_span)
{
    uintptr_t base;
    uintptr_t block_end;
    uintptr_t raw;
    uintptr_t user;
    uintptr_t need_end;
    uintptr_t split_end;
    uintptr_t allocation_end;
    size_t minimum_split;
    uintmax_t offset_value;
    uintmax_t span_value;

    if (block == NULL || !block->free || size == 0) {
        return 0;
    }

    base = (uintptr_t)block;
    if (!add_uintptr(base, block->span, &block_end)) {
        return 0;
    }
    if (!add_uintptr(base, sizeof(allocator_block) + sizeof(allocator_prefix),
                     &raw)) {
        return 0;
    }
    if (!align_up_uintptr(raw, alignment, &user) || user > block_end) {
        return 0;
    }
    if ((uintmax_t)size > (uintmax_t)(block_end - user)) {
        return 0;
    }
    if (!add_uintptr(user, size, &need_end)) {
        return 0;
    }

    allocation_end = block_end;
    minimum_split = min_split_bytes();
    if (align_up_uintptr(need_end, PTR_ALIGN, &split_end) &&
        split_end <= block_end &&
        (uintmax_t)(block_end - split_end) >= (uintmax_t)minimum_split) {
        allocation_end = split_end;
    }

    offset_value = (uintmax_t)(user - base);
    span_value = (uintmax_t)(allocation_end - base);
    if (offset_value > (uintmax_t)SIZE_MAX ||
        span_value > (uintmax_t)SIZE_MAX) {
        return 0;
    }

    *data_offset = (size_t)offset_value;
    *allocated_span = (size_t)span_value;
    return 1;
}

static allocator_block *split_tail(allocator_block *block, size_t allocated_span)
{
    allocator_block *tail;
    allocator_block *old_next;
    uintptr_t tail_address;
    size_t tail_span;

    if (block == NULL || allocated_span >= block->span) {
        return NULL;
    }
    tail_span = block->span - allocated_span;
    if (tail_span < min_split_bytes()) {
        return NULL;
    }
    if (!add_uintptr((uintptr_t)block, allocated_span, &tail_address)) {
        return NULL;
    }

    tail = (allocator_block *)tail_address;
    old_next = block->next;
    tail->span = tail_span;
    tail->user_size = 0;
    tail->data_offset = 0;
    tail->free = 1;
    tail->prev = block;
    tail->next = old_next;
    if (old_next != NULL) {
        old_next->prev = tail;
    }
    block->next = tail;
    block->span = allocated_span;
    return tail;
}

static allocator_block *find_fit(size_t alignment,
                                 size_t size,
                                 size_t *data_offset,
                                 size_t *allocated_span)
{
    allocator_block *block;

    for (block = g_head; block != NULL; block = block->next) {
        if (block->free &&
            layout_for(block, alignment, size, data_offset, allocated_span)) {
            return block;
        }
    }
    return NULL;
}

static allocator_block *block_from_user(void *ptr)
{
    uintptr_t pointer;
    uintptr_t pool_start;
    uintptr_t pool_end;
    uintptr_t block_address;
    allocator_prefix *prefix;
    allocator_block *block;

    if (ptr == NULL || g_pool_start == NULL || g_pool_end == NULL) {
        return NULL;
    }

    pointer = (uintptr_t)ptr;
    pool_start = (uintptr_t)g_pool_start;
    pool_end = (uintptr_t)g_pool_end;
    if (pointer < pool_start || pointer >= pool_end ||
        pointer - pool_start < sizeof(allocator_prefix)) {
        return NULL;
    }

    prefix = (allocator_prefix *)(pointer - sizeof(allocator_prefix));
    if (prefix->magic != PREFIX_MAGIC) {
        return NULL;
    }
    block = prefix->block;
    block_address = (uintptr_t)block;
    if (block == NULL || block_address < pool_start ||
        block_address >= pool_end ||
        (uintmax_t)(pool_end - block_address) < (uintmax_t)sizeof(*block)) {
        return NULL;
    }
    if (block->free || block->span < sizeof(*block) ||
        (uintmax_t)block->span > (uintmax_t)(pool_end - block_address)) {
        return NULL;
    }
    if (block->data_offset < sizeof(*block) + sizeof(*prefix) ||
        block->data_offset > block->span ||
        block->user_size == 0 ||
        block->user_size > block->span - block->data_offset) {
        return NULL;
    }
    if (!add_uintptr(block_address, block->data_offset, &block_address) ||
        block_address != pointer) {
        return NULL;
    }
    return block;
}

static void shrink_in_place(allocator_block *block, size_t new_size)
{
    uintptr_t base;
    uintptr_t old_end;
    uintptr_t desired_end;
    uintptr_t split_address;
    allocator_block *tail;
    allocator_block *old_next;
    size_t tail_span;

    block->user_size = new_size;
    base = (uintptr_t)block;
    if (!add_uintptr(base, block->span, &old_end) ||
        !add_uintptr(base, block->data_offset, &desired_end) ||
        !add_uintptr(desired_end, new_size, &desired_end) ||
        !align_up_uintptr(desired_end, PTR_ALIGN, &split_address) ||
        split_address <= base || split_address >= old_end) {
        return;
    }

    tail_span = (size_t)(old_end - split_address);
    if (tail_span < min_split_bytes()) {
        return;
    }

    tail = (allocator_block *)split_address;
    old_next = block->next;
    tail->span = tail_span;
    tail->user_size = 0;
    tail->data_offset = 0;
    tail->free = 1;
    tail->prev = block;
    tail->next = old_next;
    if (old_next != NULL) {
        old_next->prev = tail;
    }
    block->next = tail;
    block->span = (size_t)(split_address - base);
    merge_next(tail);
}

static int grow_in_place(allocator_block *block, size_t new_size)
{
    allocator_block *next;
    size_t current_payload;
    size_t combined_span;
    uintptr_t base;
    uintptr_t combined_end;
    uintptr_t needed_end;
    uintptr_t split_address;
    allocator_block *tail;
    allocator_block *after_next;

    current_payload = block->span - block->data_offset;
    if (new_size <= current_payload) {
        block->user_size = new_size;
        return 1;
    }

    next = block->next;
    if (next == NULL || !next->free || !blocks_adjacent(block, next) ||
        block->span > SIZE_MAX - next->span) {
        return 0;
    }
    combined_span = block->span + next->span;
    if (new_size > combined_span - block->data_offset) {
        return 0;
    }

    base = (uintptr_t)block;
    if (!add_uintptr(base, combined_span, &combined_end) ||
        !add_uintptr(base, block->data_offset, &needed_end) ||
        !add_uintptr(needed_end, new_size, &needed_end)) {
        return 0;
    }

    if (align_up_uintptr(needed_end, PTR_ALIGN, &split_address) &&
        split_address <= combined_end &&
        (uintmax_t)(combined_end - split_address) >=
            (uintmax_t)min_split_bytes()) {
        tail = (allocator_block *)split_address;
        after_next = next->next;
        tail->span = (size_t)(combined_end - split_address);
        tail->user_size = 0;
        tail->data_offset = 0;
        tail->free = 1;
        tail->prev = block;
        tail->next = after_next;
        if (after_next != NULL) {
            after_next->prev = tail;
        }
        block->next = tail;
        block->span = (size_t)(split_address - base);
    } else {
        block->span = combined_span;
        block->next = next->next;
        if (block->next != NULL) {
            block->next->prev = block;
        }
    }

    block->user_size = new_size;
    return 1;
}

void allocator_init(void *pool, size_t pool_bytes)
{
    uintptr_t raw_start;
    uintptr_t raw_end;
    uintptr_t aligned_start;
    uintmax_t available;

    g_pool_start = NULL;
    g_pool_end = NULL;
    g_head = NULL;

    if (pool == NULL || pool_bytes < sizeof(allocator_block)) {
        return;
    }

    raw_start = (uintptr_t)pool;
    if (!add_uintptr(raw_start, pool_bytes, &raw_end) ||
        !align_up_uintptr(raw_start, PTR_ALIGN, &aligned_start) ||
        aligned_start >= raw_end) {
        return;
    }

    available = (uintmax_t)(raw_end - aligned_start);
    if (available < (uintmax_t)sizeof(allocator_block) ||
        available > (uintmax_t)SIZE_MAX) {
        return;
    }

    g_pool_start = (unsigned char *)aligned_start;
    g_pool_end = (unsigned char *)raw_end;
    g_head = (allocator_block *)aligned_start;
    g_head->span = (size_t)available;
    g_head->user_size = 0;
    g_head->data_offset = 0;
    g_head->free = 1;
    g_head->prev = NULL;
    g_head->next = NULL;
}

void *allocator_aligned_alloc(size_t alignment, size_t size)
{
    allocator_block *block;
    size_t data_offset;
    size_t allocated_span;
    allocator_prefix *prefix;

    if (size == 0 || alignment == 0 ||
        (alignment & (alignment - 1)) != 0 ||
        alignment % PTR_ALIGN != 0) {
        return NULL;
    }

    block = find_fit(alignment, size, &data_offset, &allocated_span);
    if (block == NULL) {
        return NULL;
    }

    if (allocated_span < block->span &&
        split_tail(block, allocated_span) == NULL) {
        return NULL;
    }

    block->free = 0;
    block->user_size = size;
    block->data_offset = data_offset;
    prefix = (allocator_prefix *)((uintptr_t)block +
                                  data_offset - sizeof(*prefix));
    prefix->magic = PREFIX_MAGIC;
    prefix->block = block;
    return (void *)((uintptr_t)block + data_offset);
}

void *allocator_malloc(size_t size)
{
    return allocator_aligned_alloc(PTR_ALIGN, size);
}

void allocator_free(void *ptr)
{
    allocator_block *block;
    allocator_block *previous;
    allocator_prefix *prefix;

    block = block_from_user(ptr);
    if (block == NULL) {
        return;
    }

    prefix = (allocator_prefix *)((uintptr_t)ptr - sizeof(*prefix));
    prefix->magic = 0;
    block->free = 1;
    block->user_size = 0;
    block->data_offset = 0;

    previous = block->prev;
    if (previous != NULL && previous->free &&
        blocks_adjacent(previous, block)) {
        merge_next(previous);
        block = previous;
    }
    if (block->next != NULL && block->next->free &&
        blocks_adjacent(block, block->next)) {
        merge_next(block);
    }
}

void *allocator_realloc(void *ptr, size_t new_size)
{
    allocator_block *block;
    void *replacement;
    size_t copy_size;

    if (ptr == NULL) {
        return allocator_malloc(new_size);
    }

    block = block_from_user(ptr);
    if (block == NULL) {
        return NULL;
    }
    if (new_size == 0) {
        allocator_free(ptr);
        return NULL;
    }
    if (new_size == block->user_size) {
        return ptr;
    }
    if (new_size < block->user_size) {
        shrink_in_place(block, new_size);
        return ptr;
    }
    if (grow_in_place(block, new_size)) {
        return ptr;
    }

    replacement = allocator_malloc(new_size);
    if (replacement == NULL) {
        return NULL;
    }
    copy_size = block->user_size < new_size ? block->user_size : new_size;
    memmove(replacement, ptr, copy_size);
    allocator_free(ptr);
    return replacement;
}

