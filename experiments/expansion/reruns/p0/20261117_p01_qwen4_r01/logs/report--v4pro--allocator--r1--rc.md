修复完成，只修改了 allocator.c，临时文件与二进制已全部删除。

**(a) 各失败/根因（一句话each）**
- `zero_malloc` / `zero_realloc` / `edge_cases`：`malloc(0)` 被当作 1 字节分配而返回非 NULL（连带 `realloc(NULL,0)` 也非 NULL），改为返回 NULL。
- `align_invalid_word`：`aligned_alloc` 把小于 16 的对齐一律钳到 16，接受了非 `sizeof(void*)` 倍数的非法对齐（1/2/4），改为按契约校验并返回 NULL（同时 `size==0` 返回 NULL）。
- `realloc_atomic` / rng 全失败：`realloc` 原地扩容在确认能成功之前就把后续空闲块摘出链表，失败或搬迁路径把这些空间永久丢失，改为先无副作用扫描、确认可行后才提交摘除。
- rng 全失败 / 合并失败（影响 `realloc_preserve`、`realloc_semantics` 等）：`aligned_alloc` 分裂时 `nb->size = total - slack - HDR` 重复扣了一次头部、且 slack==HDR 时直接丢弃前导碎片，每次带偏移的对齐分配永久泄漏 16–32 字节导致无法合并复用，改为正确记账并把头部-only 碎片也留在空闲链表参与合并。

**(b) 修改的函数**：`allocator_malloc`、`allocator_aligned_alloc`、`allocator_realloc`、`allocator_free`（前向合并改为循环吸收，增强健壮性）。

**(c) 可见测试最后一行原文**：
```
VISIBLE TESTS PASSED
```

另：修复前用临时 scratch 复现了 7 项失败（覆盖全部证据类别），修复后全部通过；并用 40 种子 × 4000 步随机操作 + 影子内存重叠/内容校验 + ASan/UBSan 压测通过（含非对齐池基址、奇数池大小、全释放后整池合并复用）。