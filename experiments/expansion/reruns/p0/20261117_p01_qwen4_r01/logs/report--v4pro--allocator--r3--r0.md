修复完成，仅修改了 allocator.c，临时文件与二进制已全部删除。

**(a) 失败/根因（各一句话）**
1. `alignment` / `align_valid`：aligned_alloc 错误地拒绝小于 16 的对齐（1/2/4/8 均返回 NULL），且未拒绝对齐 0 —— 改为接受任意 ≥1 的 2 的幂、拒绝 0，元数据布局与对齐解耦。
2. `aligned_lifecycle` / `realloc_preserve`（及随机泄漏）：aligned_alloc 存的是 malloc 返回的**载荷指针**，而 find_header 把它当**块头指针**校验，导致对齐块的 free/realloc 永远失败（泄漏、realloc 返回 NULL）—— 改为存储真正的块头指针，并新增一个对齐字使 realloc 增长时保持原对齐。
3. `overlap_and_content` / crash / hang / `random_*`：free() 同时与前驱和后继合并时，前驱的 next 仍指向已被吞并的后继块，空闲链表出现幻影节点，后续分配重叠、踩坏链表导致死循环/崩溃 —— 合并后把前驱 next 指向存活的后续节点。
4. `zero_malloc` / `zero_realloc`：malloc(0) 返回非 NULL（realloc(NULL,0) 随之非 NULL），与规格不符 —— malloc(0) 改为返回 NULL。
5. `edge_cases` 加固：find_header 先做池内边界检查再读标签（外部/越界指针不再触发越界读），init 拒绝 NULL 池。

**(b) 修改的函数**：`allocator_init`、`allocator_malloc`、`allocator_aligned_alloc`、`find_header`、`allocator_free`、`allocator_realloc`（另更新了文件头布局注释并新增 `ALIGNED_META` 宏）。

**(c) 可见测试最后一行输出原文**：
```
VISIBLE TESTS PASSED
```

验证过程：修复前用 scratch 测试确定性复现了全部四类失败；修复后同一复现测试、40 个种子 × 20000 次随机操作（内容/对齐/重叠校验 + 全量释放后整池合并检查）及边界用例在 ASan+UBSan 下全部通过。