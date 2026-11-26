修复完成，只修改了 allocator.c，临时文件与二进制已全部删除。

**(a) 失败/根因说明**
- `realloc_semantics` / `realloc_preserve` / `realloc_atomic` / rng 全失败：realloc 原地扩容试探时先把后继空闲块摘出自由链表，失败路径却不归还，造成永久泄漏与自由链表损坏，池无法再完整合并。
- rng 全失败与 `edge_cases` 的另一根因：aligned_alloc 在 slack>0 时把新块 usable 尺寸算成 `total - slack - HDR`，少算 16 字节（新头部位于旧块 usable 区内，应为 `total - slack`），每次这类分配都使物理块链错位并泄漏 16 字节；适配检查也多加了一个 HDR。
- `edge_cases`（内部指针）：free/realloc 仅做范围+对齐检查，接受块内部指针并把用户数据当头部，导致伪造块入链表、分配重叠。
- `align_invalid_word`：aligned_alloc 未拒绝非 sizeof(void*) 倍数的对齐值（如 4）。
- `zero_malloc` / `zero_realloc`：零尺寸请求返回非 NULL，与期望的 NULL 语义不符（malloc(0)、realloc(NULL,0) 现均返回 NULL，realloc(p,0) 释放并返回 NULL）。
- 附带加固：aligned_alloc 适配检查与 carve 分裂判断改为减法形式，杜绝超大 alignment/size 的加法溢出；slack==16 时产生的 0 字节前导碎片现在也留在自由链表以便回收合并。

**(b) 修改的函数**
`allocator_init`（记录首块）、`allocator_malloc`、`allocator_aligned_alloc`、`allocator_free`、`allocator_realloc`、`carve`；新增静态助手 `block_at_user`（沿物理块链校验指针是否为真实块起点），删除不再使用的 `block_of`。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```

验证：修复前用 scratch 复现了上述全部失败类别；修复后除可见测试外，还通过了 ASan+UBSan 下 seeds 1..20、每种子 2 万步的随机 malloc/realloc/aligned/free/双重 free 压力测试（含内容保持、失败 realloc 原子性、块链完整性与全池回收检查）。