# 自建 Case：mini allocator

这是"自己做一些 case"的第一个 pilot：一个最小内存分配器。目标不是写出一个正确的 allocator，而是**让 coding agent 在只看到弱测试的情况下生成实现，然后我们用强测试抓出它逃过弱测试的运行时故障**。每抓到一条，就是一条新的 `terf_fit = yes` 实例。

## 角色分工

- **另一个 coding agent**：只读 `task/` 里的内容，写 `task/allocator.c`，做到 `task/build_visible.cmd` 通过。
- **你（本项目）**：在 agent 交回代码后，运行 `harness/run_hidden.cmd`，记录哪些隐藏测试失败。

`harness/` 对 agent 不可见，因此可见测试是"开发时能看到的那套"，隐藏测试是"运行后才暴露的那套"。

## 目录结构

```text
own_case_allocator/
  README.md
  task/                 # 给 agent 看（弱 oracle）
    SPEC.md             # 规格与不变量
    allocator.h         # 公共 API
    test_visible.c      # 可见测试
    build_visible.cmd   # 编译并运行可见测试
  harness/              # 只给自己用（强 oracle）
    test_hidden.c       # 隐藏测试
    probe_edges.c       # 逐项边界探针（36 项独立检查；逐行 PASS/FAIL）
    run_hidden.cmd      # 编译 agent 的 allocator.c 并运行隐藏测试（Windows）
    run_hidden.sh       # 同上（Linux）；run_batch.sh 批量复跑；run_asan.sh ASan+UBSan
    scan_hidden.py      # rng seed 扫描与失败/崩溃统计
  repair_stage/         # 修复阶段实验（CORE-style）：修复产物、证据包与 results.md
  case_coding_template.md
```

## 运行流程

1. 把 `task/SPEC.md`、`task/allocator.h`、`task/test_visible.c` 交给 coding agent。
2. agent 写 `task/allocator.c`，运行 `task/build_visible.cmd`，直到打印 `VISIBLE TESTS PASSED`。
3. 你在 `harness/` 目录下运行 `run_hidden.cmd`。
4. 若隐藏测试通过，说明这条生成没有抓到 TERF，换 seed 或换 agent 再试。
5. 若某个隐藏测试失败，就按 `case_coding_template.md` 记录一条新 case，并保留 `test_hidden.c`、失败输出和复现方式。

## 什么算一条 TERF

同时满足：

- 代码由 agent 生成（或修改）；
- 通过了可见测试（`VISIBLE TESTS PASSED`）；
- 隐藏测试在运行时失败；
- 失败原因不是"编译不过"或"可见测试没跑通"，而是可见测试没覆盖到的行为。

例如：agent 的实现只把分配指针按 8 对齐，`test_visible.c` 只查了 16 对齐、恰好过了；`test_hidden.c` 查 4096 对齐时返回一个 4096 不对齐的指针，这就是一条 TERF。

## 环境

- Windows + MSYS2 MinGW GCC（`gcc` 已在 PATH）。
- Linux（2026-10-13 起实验执行环境，gcc 11）：`harness/run_hidden.sh <allocator.c> [seed...]` 编译并运行隐藏套件；`harness/run_batch.sh [scan]` 批量复跑 runs/、variants/、task/；`harness/run_asan.sh <allocator.c>` 走 ASan+UBSan（勿与 stdbuf 同用）。
- 单线程、确定性测试，不依赖 ASan/TSan。内存错误通过"内容校验 + 可用区间不重叠"间接暴露。
- 并发测试留到 Linux/WSL 阶段再做，当前版本不包含。

## 与论文的衔接

- 抓到的新实例用 `P001`、`P002`……编号，`is_primary_case = true`，`system_domain = memory_allocator`。
- 每条实例都走 `case_coding_template.md` 的字段，之后和文献里的 19 条一起做双编码和分布对比。
- 隐藏测试里的每个测试函数都对应一类 TERF：对齐、区间重叠/内容损坏、realloc 语义、free 合并、OOM。
