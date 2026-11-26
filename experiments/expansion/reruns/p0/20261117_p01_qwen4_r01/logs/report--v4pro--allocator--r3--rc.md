修复完成。仅修改了 `allocator.c`，所有临时文件与二进制已删除。

**(a) 失败/根因（各一句话）：**
1. `zero_malloc` / `zero_realloc`：`allocator_malloc(0)` 把 size 改成 1 并返回非 NULL，违反契约第 2 条（也连带 `realloc(NULL,0)` 出错）。
2. `align_valid` / `alignment`：`aligned_alloc` 错误地要求 alignment ≥ 16，拒绝了合法的 `alignment == sizeof(void*) == 8`。
3. `aligned_lifecycle`：aligned 块在 payload 前存的是 malloc 返回的 payload 指针，`find_header` 却把它当块头校验 magic，导致 aligned 块永远无法 free/realloc（泄漏、realloc 返回 NULL、最终 OOM）。
4. `overlap_and_content` / `random_1001/1002` / crash / hang：`free` 同时向前、向后合并时，前驱的 `next` 仍指向已被吞并的旧节点，free 链表出现悬垂节点乃至自环，同一内存被重复分配（重叠、内容破坏、死循环）。
5. `edge_cases`：free 后 magic 不变，double-free 会把同一块二次插入 free 链表；且 `find_header` 对外来/未对齐指针直接解引用，存在越界读风险。
6. 附带根因：realloc 移动 aligned 块时用普通 malloc，丢失对齐保证。

**修复方式（非特判）：** 重写为统一块头设计——aligned 分配把前部余量切回 free 链表、payload 本身对齐，块头记录 alignment 供 realloc 保持对齐；live/free 用不同 magic 防 double-free；合并时正确重链前驱 `next`；`find_header` 先做池内边界与对齐检查再解引用；`malloc(0)` 返回 NULL。用 20 个种子 × 2 万随机操作的 ASan+UBSan 压力测试（重叠/内容/对齐/realloc 语义/合并/边界）全部通过。

**(b) 改动的函数：** `allocator.c` 内全部重写：`header_init`、`header_valid`、`find_header`、`allocator_init`、`allocator_malloc`、`allocator_aligned_alloc`、`allocator_free`、`allocator_realloc`，新增辅助函数 `round_up_size_helper`、`align_gap`、`take_block`（删除了原 tag 机制）。`allocator.h`、`test_visible.c` 未动。

**(c) 可见测试最后一行输出原文：**
```
VISIBLE TESTS PASSED
```