修复完成，仅修改了 `allocator.c`（`allocator.h`、`test_visible.c` 未动），所有临时文件与二进制已删除。

**(a) 各失败/根因（一句话）**
- `zero_malloc` / `zero_realloc`：`malloc(0)` 把请求向上取整到 16 后照常分配，未返回 NULL，连带 `realloc(NULL,0)` 也返回非空。
- `align_valid`：对齐校验用 `alignment < 16` 误拒了合法的 8 字节对齐；且当对齐产生的前导间隙 `< SPLIT_MIN` 时直接 `continue` 放弃整个空闲块，导致 32/64 等对齐在大池上返回 NULL。
- `coalesce_orders` / `coalesce_aligned` / `random_*`：`free` 合并相邻空闲块时只累加 `total` 却不更新 `usable`，合并后的大块仍按旧的小容量参与首次适配，无法承接大请求。
- 崩溃（ASan SEGV / _footer 被 payload 覆盖_）：`shrink_to` 与对齐分配产生的空闲碎片直接 `list_insert` 而不与相邻空闲块合并，破坏了"相邻块不同时为空"的不变量，进而产生悬空/重叠的空闲链表节点。
- `realloc_preserve` / `realloc_atomic`：原地增长路径即使合并后仍不够也会先把相邻空闲块吞进原块，失败时原块已被改动；超大请求未提前拒绝。

**(b) 改动的函数**
新增统一释放/合并辅助函数 `release_block`（合并前后空闲块并重算 `usable`）；重写 `shrink_to`、`allocator_malloc`、`allocator_aligned_alloc`、`allocator_free`、`allocator_realloc`，并整理 `allocator_init` 的状态重置。所有产生空闲块的路径都改走 `release_block`，对齐校验改为"2 的幂且为 `sizeof(void*)` 倍数"，前导小间隙改为向前跳到下一个可分裂的对齐地址，尺寸/对齐均加溢出与零值防护。

**(c) 可见测试最后一行原文**
```
VISIBLE TESTS PASSED
```

验证：ASan/UBSan 下复现脚本（含各审计项 + 20 个随机种子压力测试）全部通过；内部一致性校验器对种子 1..120 均无腐败、无 stale usable、无相邻空闲块。