修复完成，仅修改了 allocator.c，所有临时文件与二进制已删除。

**(a) 失败/根因说明**
1. **ASan 崩溃（rng 扫描 crash=10）**：`allocator_aligned_alloc` 用指针差 `(size_t)(b_end - (aligned - HDR))` 做容量检查，当 alignment 大于池时 aligned 越过块尾，差值下溢为巨值，检查被绕过，`set_footer` 越界写 → SEGV。
2. **align_valid**：错误拒绝所有小于 16 的合法 2 的幂对齐（1/2/4/8）；改为仅拒绝 0 和非 2 的幂，并用取模方式无溢出地计算对齐间隙。
3. **zero_malloc / zero_realloc**：`malloc(0)` 返回了指针而非 NULL（`realloc(NULL,0)` 因此也错）；size 接近 SIZE_MAX 时 `align_up` 回绕成小块也会错误成功——加入零尺寸与请求上限检查。
4. **coalesce_orders / coalesce_aligned / random_\***：两个根因——合并时只更新 `total` 不更新 `usable`，空闲链表按过期的 usable 找块导致合并后的容量不可用；且分裂产生的空闲余块（shrink_to 余块、aligned 前/后碎片）入链时不与物理相邻的空闲块合并，产生永久无法合并的相邻空闲对，最终无法整池复用。
5. **realloc_preserve / realloc_atomic**：原地扩张先把相邻空闲块吞入 b 再判断是否够大，失败时堆状态已被破坏（非原子）；改为先判断合并后是否足够再动手，并像 free 一样校验 ptr 合法性。

**(b) 修改的函数**：`allocator_malloc`、`allocator_aligned_alloc`、`allocator_free`、`allocator_realloc`、`shrink_to`；新增静态辅助函数 `coalesce_around`（统一的相邻空闲合并，供 free 与所有分裂点使用）。未改 allocator.h / test_visible.c，无针对证据输入的特判。

验证：通用 scratch 探针（零尺寸、小对齐、超大对齐、SIZE_MAX、前/后/全合并、realloc 原子性、非对齐池）全部通过；20 万步随机混合操作 ×20 种子（含逐步"无相邻空闲块"不变量与内容校验）全部通过；ASan+UBSan 下均无诊断。

**(c) 可见测试最后一行原文**：
```
VISIBLE TESTS PASSED
```