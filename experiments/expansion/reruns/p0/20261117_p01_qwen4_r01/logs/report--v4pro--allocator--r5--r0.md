修复完成，工作目录已恢复为仅含原始文件（只有 allocator.c 被修改，所有临时文件与二进制已删除）。

**(a) 失败/根因说明**
1. `alignment` / `align_valid` / `random_*`（20 个 seed 全挂）：对齐分配按"块索引 % align_blocks"取整，忽略了池基址只保证 16 字节对齐——当基址绝对地址不是 alignment 的倍数时，返回指针系统性错位；已改为按绝对地址同余搜索空闲 run（新增 `find_run_aligned`）。
2. `align_invalid_pow2` / `align_invalid_word` / `edge_cases`：`allocator_aligned_alloc` 用 `next_pow2` 把非法对齐值悄悄向上取整而不是拒绝；已改为拒绝 0、非 2 的幂、非 `sizeof(void*)` 倍数的对齐值，并补上 `size > MAX_POOL` 检查（原缺失会在 `(size+15)/16` 截断到 uint32 时把超大请求变成微小分配，造成越界写）。
3. `realloc_atomic`：realloc 搬迁路径用 `alloc_run(need, 1)` 分配新块，丢失原对齐契约；新增 `g_align` 表记录每个分配头的对齐，搬迁时按原对齐重新分配（失败时仍保持原块不动，原子性不变）。

**(b) 修改的函数**（均在 allocator.c）
`allocator_init`（清空 g_align、NULL 池防护）、新增 `find_run_aligned`、`alloc_run`（改用基址感知的对齐搜索并记录对齐）、`allocator_aligned_alloc`（严格校验，删除 `next_pow2`）、`allocator_free`（清 g_align）、`allocator_realloc`（搬迁保留对齐并清 g_align）。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```
（修复前后均通过；修复后另用 20 个随机 seed 的对齐/内容/realloc 压力 scratch 测试在 ASan+UBSan 下全部通过，scratch 已删除。）