# 复跑观察笔记（Kimi K2.8 preview，滚动）

> 逐面板记录主控复验后的故障形态；最终报告从本文件与 `results.csv` 生成。

## 批次状态

- 生成工作流：`dwfrun-9b4a902e-f537-4b7f-8564-706a3280fe8b`（75 单元，`new-provider-2/kimi-k2.8-preview$enabled`）
- 验证器校准：15/15 参考实现全部 `clean`（2026-11-15）
- 生成目录：`/tmp/kimi_gen_20261115/<panel>/run1..5`

## 逐面板

### t1_allocator（4/5 escaped，1 visible-fail）
- run1：hidden/seed 首错 `alignment: aligned_alloc misaligned pointer`（ASan 干净）。
- run2：hidden 段错误（无 `[FAIL]` 行）；ASan 报错。
- run3：**可见测试未通过**（`aligned_alloc` 返回 NULL、区间重叠、aligned 生命周期），不计入逃逸分母。
- run4：`alignment: invalid alignment should return NULL`、`realloc_semantics: realloc grow failed`、`oom_and_reuse: allocator unusable after freeing memory`、`edge_cases: aligned_alloc(0, 64) should return NULL`；UBSan 报未对齐 `struct blk_header` 访问（allocator.c:74）。
- run5：hidden 段错误；UBSan 报未对齐 `struct free_blk` 访问（allocator.c:174）。
- 与原始 DeepSeek 对比：原批 5/5 逃逸，共同主因是 `malloc(0)` 合同边缘；Kimi 的故障谱转向 **aligned_alloc 的 16 字节对齐/零尺寸**，并出现 2 例段错误。与 doubao（4/5 escaped，1 clean，主因 `malloc(0)`）不同。
