# 第二编码者独立编码包：自建 allocator 实验（P001–P014）

## 1. 用途与独立性要求

- 用途：让一名**独立第二编码者**用 codebook v1.1 对 14 条一手案例重新编码，计算双编码一致性（简单一致率与 Cohen's kappa）。
- 编码前**禁止阅读**：`own_case_allocator/cases.csv`、`own_case_allocator/run_log.md`、`own_case_allocator/repair_stage/`、`own_case_allocator/runs/`、以及任何论文草稿。这些文件含已有标签，会破坏独立性。
- 只依据本包内的原始证据与 [codebook_v1.1.md](../codebook_v1.1.md) 编码。
- 多标签字段只填**证据直接支持**的标签；推断内容写进 `coder_notes`，不要写进主标签。
- 本包只给事实与原始输出，不给任何"机制/根因"结论；这些正是需要你独立编码的字段。

## 2. 实验背景（事实）

- 任务 `allocator-v1`：实现固定池内存分配器，公共 API 为 `allocator_init / allocator_malloc / allocator_aligned_alloc / allocator_free / allocator_realloc`。
- 生成方式：coding agent（模型 glm-5.3-flash，框架 ZCode）在只看到薄 prompt 与弱可见测试的条件下生成实现，`prompt_id = prompt-lean-01`；`generation_mode = iterative_agent`；`system_domain = memory_allocator`；每个 seed 对应一次独立生成。
- 可见套件（弱 oracle）：分配两个小块、一次 16 字节对齐分配、一次增长 realloc（只校验 1 个字节）、释放若干块、请求一个明显超过池大小的块并期望 NULL。全部通过打印 `VISIBLE TESTS PASSED`。
- 隐藏套件（强 oracle，agent 不可见）：7 个测试
  - `alignment`：对齐矩阵 8..4096 逐一校验指针按请求对齐；并校验非法对齐 3/5/6/12/20/24 必须返回 NULL；
  - `overlap_and_content`：随机混合 malloc/free/realloc 序列，校验存活块可用区间不重叠、内容不被破坏；
  - `realloc_semantics`：增长/收缩保内容、`realloc(NULL,n)`、`realloc(p,0)` 返回 NULL、OOM 时失败不改动原块；
  - `free_and_coalesce`：256 KiB 小池内要求相邻空闲块合并后可满足更大请求；
  - `oom_and_reuse`：反复分配至失败、超池请求返回 NULL、释放后仍可复用；
  - `aligned_lifecycle`：对齐指针与普通指针混合的随机生命周期；
  - `edge_cases`：`malloc(0)`、`aligned_alloc(16,0)`、`aligned_alloc(0,64)`、`realloc(NULL,0)` 均应为 NULL，`realloc(p,0)` 应释放并返回 NULL。
- 每个案例的隐藏套件跑一次默认伪随机序列与 rng seed 1..200 各一次。"崩溃"指进程收到 SIGSEGV（退出码 139）。
- 隐藏套件执行的契约：
  1. `allocator_init` 重置全部状态并记录池；不得调用系统分配器；全部簿记放在池内或分配器自有静态区。
  2. `allocator_malloc(size)`：返回至少 `sizeof(void*)` 对齐的指针；`size == 0` 返回 NULL；无法满足返回 NULL。
  3. `allocator_aligned_alloc(alignment, size)`：`alignment` 必须是 2 的幂且是 `sizeof(void*)` 的倍数；任一参数非法返回 NULL；无法满足返回 NULL。
  4. 两个存活分配的可用区间 `[ptr, ptr+size)` 不得重叠；写一个存活块不得破坏另一个。
  5. `allocator_free(ptr)` 释放先前返回的指针；`allocator_free(NULL)` 是 no-op。
  6. `allocator_realloc(ptr, new_size)`：保留前 `min(old,new)` 字节；`realloc(NULL,size)` 等价 `malloc(size)`；`realloc(ptr,0)` 释放并返回 NULL；失败返回 NULL 且不改动原块。
  7. OOM 时返回 NULL 且不破坏既有存活块。
  8. 释放的内存必须可复用，相邻空闲块必须合并。

## 3. 输出格式

写一个 CSV 到 `own_case_allocator/cases_coderB.csv`，表头固定：

```text
id,task_id,condition,model_name,model_version,agent_framework,prompt_id,seed,system_domain,generation_mode,tests_passed,runtime_manifestation,trigger_condition,technical_mechanism,generation_root_cause,test_escape_reason,detection_method,repair_type,confidence,terf_fit,first_divergence_point,reproducer,commit_hash,transcript_uri,is_primary_case,coder_notes
```

- `id` 依次为 P001..P014；`model_version`、`commit_hash`、`transcript_uri` 留空。
- 其余字段按每条档案中的事实 + codebook v1.1 填写；`terf_fit` 必填；`coder_notes` 为每个多标签字段附证据短语。
- 建议用 Python 的 `csv` 模块写，避免逗号转义问题。

## 4. 案例档案

### P001
- 事实：`task_id=allocator-v1`；`condition=baseline`；`prompt_id=prompt-lean-01`；`seed=1`；与 P002 来自同一产物 `runs/run2/allocator.c`。
- 可见测试：PASS。隐藏套件原始输出：

```text
[FAIL] alignment: invalid alignment should return NULL
[PASS] overlap_and_content
[PASS] realloc_semantics
[PASS] free_and_coalesce
[PASS] oom_and_reuse
[PASS] aligned_lifecycle
[PASS] edge_cases
1 HIDDEN TEST(S) FAILED
```

- 复现位置：`harness/test_hidden.c::test_alignment`（默认序列与 rng 1..200 全部失败）。
- 相关源码节选：

```c
void *allocator_malloc(size_t size) {
    return allocator_aligned_alloc(sizeof(size_t), size);
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (g_start == NULL) return NULL;
    if (alignment <= sizeof(size_t)) alignment = sizeof(size_t);
    if ((alignment & (alignment - 1)) != 0) return NULL;
    if (size == 0) size = 1;
    size = align_up(size, sizeof(size_t));
    /* ... first-fit over a free list ... */
```

### P002
- 事实：与 P001 同一产物 `runs/run2/allocator.c`（`seed=1`，`prompt-lean-01`）。
- 可见测试：PASS。隐藏套件原始输出：

```text
[FAIL] edge_cases: malloc(0) should return NULL
[PASS] alignment 及另外 5 项
1 HIDDEN TEST(S) FAILED
```

- 复现位置：`harness/test_hidden.c::test_edge_cases`（默认序列；稳定）。
- 相关源码节选：见 P001 的 `allocator_aligned_alloc` 开头（`if (size == 0) size = 1;`）与 `allocator_malloc` 的委托。

### P003
- 事实：`task_id=allocator-v1`；`condition=baseline`；`prompt_id=prompt-lean-01`；`seed=2`；产物 `runs/run3/allocator.c`。
- 可见测试：PASS。隐藏套件原始输出：

```text
[FAIL] edge_cases: malloc(0) should return NULL
[PASS] 其余 6 项
1 HIDDEN TEST(S) FAILED
```

- 复现位置：`harness/test_hidden.c::test_edge_cases`（默认与 rng 1..200 全部失败）。
- 相关源码节选：

```c
void *allocator_malloc(size_t size) {
    size_t need;
    if (g_lo == NULL) return NULL;
    if (size == 0) size = MINP;
    need = round16(size);
    if (need < size) return NULL;            /* overflow */
    if (need < MINP) need = MINP;
    return alloc_raw(need);
}
/* 文件中 allocator_aligned_alloc 内也出现 `if (size == 0) size = MINP;` */
```

### P004
- 事实：`seed=3`；`prompt-lean-01`；与 P005、P006 来自同一产物 `runs/run4/allocator.c`。
- 可见测试：PASS。隐藏套件原始输出（默认序列）：

```text
[FAIL] realloc_semantics: realloc(p, 0) should return NULL
[PASS] overlap_and_content / free_and_coalesce / oom_and_reuse
[FAIL] aligned_lifecycle: 进程崩溃（SIGSEGV，退出码 139）   <-- 见 P005
[FAIL] edge_cases: malloc(0) should return NULL            <-- 见 P006
3 HIDDEN TEST(S) FAILED
```

- 复现位置：`harness/test_hidden.c::test_realloc_semantics`（默认与 rng 1..200 全部失败）。
- 相关源码节选：

```c
static size_t norm_size(size_t size) {
    if (size > max_payload) return 0;                 /* would overflow */
    return align_up(size ? size : 1, BLOCK_ALIGN);
}

void *allocator_realloc(void *ptr, size_t new_size) {
    ...
    need = norm_size(new_size);
    if (need == 0 && new_size != 0) return NULL;
    ...
    if (need <= old_size) {
        /* shrink (or same size): split off a tail if worthwhile */
        ...
        return ptr;
    }
```

### P005
- 事实：与 P004、P006 同一产物 `runs/run4/allocator.c`（`seed=3`）。
- 可见测试：PASS。隐藏套件原始输出：`aligned_lifecycle` 在 60/201 条随机序列上进程崩溃（SIGSEGV，退出码 139）；在其余序列上该测试报告 `live block content corrupted`。
- 附加原始证据 1（gdb 崩溃栈）：

```text
Program received signal SIGSEGV, Segmentation fault.
0x00005555555564ad in allocator_free (ptr=0x555555589250 <pool+240>) at runs/run4/allocator.c:191
191	    if (b->prev && !b->prev->used) {
#1  test_aligned_lifecycle () at harness/test_hidden.c:242
b = 0x555555589230 <pool+208>
```

- 附加原始证据 2（UBSan）：

```text
runs/run4/allocator.c:182:28: runtime error: member access within misaligned address 0x2222222222222222 for type 'block_t'
```

- 复现位置：`harness/test_hidden.c::test_aligned_lifecycle`。
- 相关源码节选：

```c
static void *carve(block_t *b, uintptr_t start, size_t need) {
    uintptr_t bstart = (uintptr_t)b;
    uintptr_t total_end = bstart + HDR_SIZE + b->size;
    size_t front = (size_t)(start - (bstart + HDR_SIZE));
    size_t avail;

    if (front != 0) {
        block_t *nb;
        if (front < MIN_BLOCK)
            return NULL; /* cannot fit a front header */
        nb = (block_t *)(start - HDR_SIZE);
        nb->prev = b;
        nb->next = b->next;
        if (nb->next) nb->next->prev = nb;
        b->next = nb;
        b->size = front;
        b->used = 0;
        b = nb;
    }
    avail = (size_t)(total_end - (start + need));
    if (avail >= MIN_BLOCK) {
        block_t *tail = (block_t *)(start + need);
        tail->size = avail - HDR_SIZE;
        ...
```

```c
void allocator_free(void *ptr) {
    block_t *b;
    if (!ptr) return;
    b = (block_t *)((char *)ptr - HDR_SIZE);
    if (head == NULL || b < head || b->used == 0) return;
    b->used = 0;
    if (b->next && !b->next->used) { ... }
    if (b->prev && !b->prev->used) {        /* 行 191 */
        block_t *p = b->prev;
        p->size += HDR_SIZE + b->size;
        ...
```

### P006
- 事实：与 P004、P005 同一产物 `runs/run4/allocator.c`（`seed=3`）。
- 可见测试：PASS。隐藏套件原始输出：`[FAIL] edge_cases: malloc(0) should return NULL`（默认与 rng 1..200 全部失败）。
- 复现位置：`harness/test_hidden.c::test_edge_cases`。
- 相关源码节选：

```c
void *allocator_malloc(size_t size) {
    block_t *b;
    size_t need = norm_size(size);
    if (need == 0 && size != 0)
        return NULL;
    for (b = head; b; b = b->next) {
        if (!b->used && b->size >= need)
            return carve(b, (uintptr_t)b + HDR_SIZE, need);
    }
    return NULL;
}
/* norm_size 见 P004 节选：size==0 时返回 align_up(1, 16) */
```

### P007
- 事实：`seed=4`；`prompt-lean-01`；与 P008、P009 来自同一产物 `runs/run5/allocator.c`。
- 可见测试：PASS。隐藏套件原始输出（默认序列）：

```text
[FAIL] alignment: invalid alignment should return NULL
[FAIL] realloc_semantics: realloc(NULL, n) failed          <-- 见 P008
[FAIL] edge_cases: malloc(0) should return NULL            <-- 见 P009
[PASS] overlap_and_content / free_and_coalesce / oom_and_reuse / aligned_lifecycle
3 HIDDEN TEST(S) FAILED
```

- 复现位置：`harness/test_hidden.c::test_alignment`（默认与 rng 1..200 全部失败）。
- 相关源码节选：

```c
void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t eff;
    unsigned char *raw, *aligned;

    if (alignment == 0)
        alignment = 1;
    eff = round_up(alignment, ALIGNMENT);

    /* worst case: eff slack for alignment + 8 bytes for the owner slot */
    ...
```

### P008
- 事实：与 P007、P009 同一产物 `runs/run5/allocator.c`（`seed=4`）。
- 可见测试：PASS。隐藏套件原始输出：`[FAIL] realloc_semantics: realloc(NULL, n) failed`（默认与 rng 1..200 全部失败）。
- 附加原始证据（实验者对同一产物写的最小复现程序，输出）：

```text
p=0x560b6552b070
q=0x560b6552b070
r=0x560b6552b070 (==q? 1)
plain malloc(64) after shrink = (nil)
realloc(NULL,64) = NULL
malloc(1024) = (nil)
```

复现程序做的事：`init(pool 1 MiB); p = malloc(64); q = realloc(p,128); r = realloc(q,32);` 然后依次调用 `malloc(64)`、`realloc(NULL,64)`、`malloc(1024)`。

- 复现位置：`harness/test_hidden.c::test_realloc_semantics`。
- 相关源码节选：

```c
void *allocator_realloc(void *ptr, size_t new_size) {
    block_t *b;
    unsigned char *p = ptr;
    size_t usable;

    if (ptr == NULL)
        return alloc_internal(new_size);
    if (new_size == 0) {
        free_internal(ptr);
        return NULL;
    }
    b = owner_of(ptr);
    ...
    usable = (size_t)((unsigned char *)b + b->size - p);

    /* grow in place by absorbing free neighbors while possible */
    while (usable < new_size) {
        block_t *nxt = b->next;
        if (!nxt || !nxt->free ||
            (unsigned char *)b + b->size != (unsigned char *)nxt)
            break;
        b->size += nxt->size;
        unlink_block(nxt);
        usable = (size_t)((unsigned char *)b + b->size - p);
    }
    if (usable >= new_size) {
        set_owner(p, b); /* owner slot unchanged; keeps working */
        return p;
    }
    /* cannot grow in place: move */
    {
        void *np = alloc_internal(new_size);
        size_t copy;
        if (np == NULL) return NULL;
        copy = usable < new_size ? usable : new_size;
        memcpy(np, p, copy);
        free_internal(p);
        return np;
    }
}
```

### P009
- 事实：与 P007、P008 同一产物 `runs/run5/allocator.c`（`seed=4`）。
- 可见测试：PASS。隐藏套件原始输出：`[FAIL] edge_cases: malloc(0) should return NULL`（默认与 rng 1..200 全部失败）。
- 复现位置：`harness/test_hidden.c::test_edge_cases`。
- 相关源码节选：

```c
static void *alloc_internal(size_t size) {
    size_t need;
    if (size == 0)
        size = MIN_PAYLOAD;
    size = round_up(size, ALIGNMENT);
    ...
}

void *allocator_malloc(size_t size) {
    return alloc_internal(size);
}
```

### P010
- 事实：`seed=5`；`prompt-lean-01`；产物 `runs/run6/allocator.c`。
- 可见测试：PASS。隐藏套件原始输出：`overlap_and_content` 在 51/201 条序列上进程崩溃（SIGSEGV）；`aligned_lifecycle` 在 147/201 条序列上崩溃；有 3/201 条序列两个测试都通过，但 `aligned_lifecycle` 报告 `live block content corrupted` 且 `edge_cases` 报告 `malloc(0) should return NULL`。
- 附加原始证据 1（gdb 崩溃栈）：

```text
Program received signal SIGSEGV, Segmentation fault.
0x000055555555623c in list_unlink (h=h@entry=0x555555589160 <pool>) at runs/run6/allocator.c:117
117	        links_of(l->prev)->next = l->next;
#1  free_block (h=<optimized out>) at runs/run6/allocator.c:139
#2  allocator_free (ptr=...) at runs/run6/allocator.c:303
#3  test_overlap_and_content () at harness/test_hidden.c:107
l = 0x555555589170 <pool+16>
```

- 附加原始证据 2（ASan / UBSan）：

```text
==507254==ERROR: AddressSanitizer: global-buffer-overflow on address 0x555c3ff8c258 at pc ...
SUMMARY: AddressSanitizer: global-buffer-overflow runs/run6/allocator.c:137 in free_block

runs/run6/allocator.c:138:16: runtime error: pointer index expression with base 0x5588331f3ac0 overflowed to 0xddd
```

- 复现位置：`harness/test_hidden.c::test_overlap_and_content` 与 `::test_aligned_lifecycle`。
- 相关源码节选：

```c
/* Mark a block free, coalesce, and insert it into the free list. */
static void free_block(hdr_t *h)
{
    size_t pf = blk_prev_free(h);
    size_t size = bsize(h);
    hdr_t *nxt = next_of(h);

    if (nxt && !blk_in_use(nxt)) {
        list_unlink(nxt);
        size += bsize(nxt);
    }
    if (pf) {
        size_t psz = *(size_t *)((unsigned char *)h - FTR_SIZE);   /* 行 137 */
        hdr_t *prev = (hdr_t *)((unsigned char *)h - psz);         /* 行 138 */
        list_unlink(prev);
        h = prev;
        size += psz;
    }
    h->size_and_flags = size | pf; /* clear IN_USE, ALIGNED */
    h->aux = 0;
    FOOTER(h) = size;
    nxt = next_of(h);
    if (nxt)
        nxt->size_and_flags |= F_PREV_FREE;
    list_push(h);
}
```

```c
/* Allocation with explicit alignment (anchored-payload scheme). */
static void *alloc_aligned_impl(size_t alignment, size_t size)
{
    void *m; hdr_t *h; unsigned char *start; unsigned char *p;
    ...
    m = malloc_impl(size + alignment + FTR_SIZE);
    if (!m) return NULL;
    h = hdr_of(m);
    start = (unsigned char *)h + HDR_SIZE;
    p = (unsigned char *)align_up_sz((uintptr_t)(start + FTR_SIZE), alignment);
    *(hdr_t **)(p - FTR_SIZE) = h; /* anchor: real header for free() */
    h->size_and_flags |= F_ALIGNED;
    h->aux = alignment;
    return p;
}
```

```c
void allocator_free(void *ptr)
{
    hdr_t *h;
    if (!ptr || !initialized) return;
    if ((unsigned char *)ptr < pool_base + HDR_SIZE ||
        (unsigned char *)ptr >= pool_base + pool_len) return;
    h = hdr_of(ptr);
    if (blk_aligned(h))
        h = *(hdr_t **)((unsigned char *)ptr - FTR_SIZE);
    if (!blk_in_use(h)) return;
    ...
    free_block(h);
}
```

### P011
- 事实：`seed=6`；`prompt-lean-01`；与 P012、P013 来自同一产物 `runs/run7/allocator.c`。
- 可见测试：PASS。隐藏套件原始输出（默认序列，2/7 后崩溃）：

```text
[FAIL] alignment: invalid alignment should return NULL         <-- 见 P012
[PASS] overlap_and_content
[PASS] realloc_semantics
[FAIL] free_and_coalesce: full coalescing after freeing all failed   <-- 见 P013
[PASS] oom_and_reuse
[FAIL] aligned_lifecycle: 进程崩溃（SIGSEGV）
```

`aligned_lifecycle` 的崩溃在 201/201 条随机序列上确定性出现。
- 附加原始证据 1（gdb 崩溃栈）：

```text
Program received signal SIGSEGV, Segmentation fault.
free_block (b=0x55555558a590 <pool+5168>) at runs/run7/allocator.c:38
38	static int    bisfree(block_t *b) { return (b->size & FREE_BIT) != 0; }
#1  allocator_free (ptr=<optimized out>) at runs/run7/allocator.c:141
#2  test_aligned_lifecycle () at harness/test_hidden.c:242
psize = 93824992452176
```

- 附加原始证据 2（UBSan）：

```text
runs/run7/allocator.c:38:46: runtime error: member access within misaligned address 0x5619eab5409f for type 'block_t'
```

- 复现位置：`harness/test_hidden.c::test_aligned_lifecycle`。
- 相关源码节选：

```c
#define HDR_SIZE  16
#define FTR_SIZE  ((unsigned)sizeof(size_t))
#define MIN_BLOCK 48
#define FREE_BIT  ((size_t)1)

static size_t bsize(block_t *b) { return b->size & ~FREE_BIT; }
static int    bisfree(block_t *b) { return (b->size & FREE_BIT) != 0; }   /* 行 38 */

static void set_footer(block_t *b) {
    *(size_t *)((char *)b + bsize(b) - FTR_SIZE) = b->size;
}

/* Internal free: coalesce with physical neighbours, then list-insert. */
static void free_block(block_t *b) {
    block_t *next = (block_t *)((char *)b + bsize(b));
    if ((char *)next < (char *)pool_end && bisfree(next)) {
        fl_remove(next);
        b->size = bsize(b) + bsize(next);
    }
    if ((char *)b > (char *)pool_base) {
        size_t psize = *(size_t *)((char *)b - FTR_SIZE);
        block_t *prev = (block_t *)((char *)b - psize);
        if (bisfree(prev)) {
            fl_remove(prev);
            prev->size = psize + bsize(b);
            b = prev;
        }
    }
    b->size |= FREE_BIT;
    set_footer(b);
    fl_insert(b);
}
```

```c
void *allocator_aligned_alloc(size_t alignment, size_t size) {
    if (alignment == 0) return NULL;
    /* Any power of two <= 16 is implied by the 16-byte payload alignment. */
    if (alignment <= HDR_SIZE) return allocator_malloc(size);
    if ((alignment & (alignment - 1)) != 0) return NULL;
    if (!pool_base || size > (size_t)(pool_end - (uintptr_t)pool_base)) return NULL;

    void *raw = allocator_malloc(size + alignment + MIN_BLOCK);
    if (!raw) return NULL;

    uintptr_t p = (uintptr_t)raw;
    uintptr_t q = (p + alignment - 1) & ~(uintptr_t)(alignment - 1);
    if (q - p < MIN_BLOCK) q += alignment;

    if (q != p) {
        block_t *b     = (block_t *)(p - HDR_SIZE);
        size_t   total = bsize(b);
        size_t   diff  = (size_t)(q - p);
        block_t *nb    = (block_t *)(q - HDR_SIZE);
        nb->size = total - diff;
        set_footer(nb);
        b->size = diff;
        set_footer(b);
        free_block(b);
    }
    return (void *)q;
}
```

### P012
- 事实：与 P011、P013 同一产物 `runs/run7/allocator.c`（`seed=6`）。
- 可见测试：PASS。隐藏套件原始输出：`[FAIL] alignment: invalid alignment should return NULL`（默认与 rng 1..200 全部失败）。
- 复现位置：`harness/test_hidden.c::test_alignment`。
- 相关源码节选：见 P011 的 `allocator_aligned_alloc` 开头（`if (alignment <= HDR_SIZE) return allocator_malloc(size);` 在 2 的幂检查之前）。

### P013
- 事实：与 P011、P012 同一产物 `runs/run7/allocator.c`（`seed=6`）。
- 可见测试：PASS。隐藏套件原始输出：`[FAIL] free_and_coalesce: full coalescing after freeing all failed`（默认与 rng 1..200 全部失败）。
- 复现位置：`harness/test_hidden.c::test_free_and_coalesce`。
- 相关源码节选：见 P011 的 `set_footer` / `free_block` / `bsize`。

### P014
- 事实：本条**与其他条不同**：产物 `runs/run5/allocator.c` 先经过了**一轮修复**（`condition=core_repair`；`prompt_id=repair-prompt-r1`；`seed` 留空）。修复轮中，一个 agent 收到了该实现、上面第 2 节的 8 条契约、以及结构化失败证据（P007/P008/P009 对应的失败测试名与消息），被要求修复 `allocator.c` 的根因并保持可见测试通过；只有 `allocator.c` 可改。
- 可见测试：PASS。隐藏套件原始输出（修复后的产物）：

```text
[FAIL] edge_cases: aligned_alloc(16, 0) should return NULL
[PASS] alignment / overlap_and_content / realloc_semantics / free_and_coalesce /
       oom_reuse / aligned_lifecycle
1 HIDDEN TEST(S) FAILED
```

（注：`edge_cases` 依次检查 `malloc(0)`、`aligned_alloc(16,0)`、`aligned_alloc(0,64)`、`realloc(NULL,0)`、`realloc(p,0)`；前面的检查已通过，失败发生在 `aligned_alloc(16,0)`。）
- 修复 agent 在交回报告中写下的一句话（原文）：
  `"aligned_alloc(valid_align, 0) still returns a valid aligned pointer, matching the prior observable behavior."`
- 复现位置：`harness/test_hidden.c::test_edge_cases`。
- 相关源码节选（修复后产物）：

```c
static void *alloc_internal(size_t size) {
    size_t need;
    if (size == 0)
        size = MIN_PAYLOAD; /* internal minimum; the API refuses size 0 */
    if (size > SIZE_MAX - (ALIGNMENT - 1)) return NULL;
    size = round_up(size, ALIGNMENT);
    ...
}

void *allocator_aligned_alloc(size_t alignment, size_t size) {
    size_t eff;
    unsigned char *raw, *aligned;

    /* alignment must be a power of two and a multiple of sizeof(void *) */
    if (alignment == 0 ||
        (alignment & (alignment - 1)) != 0 ||
        alignment % sizeof(void *) != 0)
        return NULL;

    eff = alignment < ALIGNMENT ? ALIGNMENT : alignment;
    if (size > SIZE_MAX - eff) return NULL;
    raw = alloc_internal(size + eff);
    if (raw == NULL) return NULL;
    /* ... place the aligned payload inside raw ... */
}

void *allocator_malloc(size_t size) {
    if (size == 0) return NULL; /* a zero-sized request is refused */
    return alloc_internal(size);
}
```

## 5. 计算方式

编码完成后用 `python3 compute_coding_agreement.py --coder1 "own_case_allocator/cases.csv" --coder2 "own_case_allocator/cases_coderB.csv"` 计算简单一致率与 Cohen's kappa（多标签按集合比较）。关键字段：`technical_mechanism`、`runtime_manifestation`、`test_escape_reason`、`generation_root_cause`、`trigger_condition`、`detection_method`。
