# 实验 A：契约 / 判定器 / 修复的三因子分解

日期：2026-10-29。目的：回答 PCDS 的 bundle 混杂问题（审稿人一定会问），并避免重新生成 30 个产物。

## 1. 设计

因子：

- 契约：生成器看到薄 prompt（header + 可见测试）还是完整 `contract.md`；
- 判定器：visible gate 还是 CORE gate（隐藏 6/6 + 探针 + ASan + 20 seed）；
- 修复：CORE 臂在 round 0 失败后是否进入修复循环。

2×2 外加固修复前后：

| 契约 / 判定器 | visible gate | CORE gate (round 0) | CORE gate (修复后) |
|---|---|---|---|
| 薄 prompt | 15/15（构造性） | 6/15 | — |
| 完整契约 | 15/15 | 9/15 | 15/15 |

数据来自 `rq6/results.csv` 的逐轮 gate 记录（每个 artifact 的 visible/hidden/20-seed/探针/ASan）。
不需要新生成：CORE 臂的 round-0 判定已经从 GATE_0 记录中恢复；只有 round-0 的**源码**在修复时被覆盖，
这是 PCDS 已知的协议缺陷，A 不依赖源码。

## 2. 结果

- 契约效应（薄 → 完整，同一 CORE 判定器，round 0）：5 好 / 2 坏，净 +3，精确 McNemar p=0.453。
  分任务：syscall 0/5→5/5，kernel 1/5→0/5，capability 5/5→4/5。
  kernel 的失败在两侧都是 `condvar_wait_signal`；薄臂的 1 次通过是未复现的偶然。
- 修复效应（round 0 → final）：6 好 / 0 坏，p=0.031。
- 流水线（baseline → CORE final）：9 好 / 0 坏，p=0.0039（即 PCDS 头条）。

判定器组件：hidden 默认通过 ⇒ 20 seed 全清 ⇒ 探针 0 失败 ⇒ ASan clean，四者对 artifact 级判定完全一致；
探针/ASan/20 seed 在这批产物上没有增加判定产出（价值在定位与置信）。

完整表格与解读：`results_a.md`（`python3 analyze_ablation.py --write` 重算）。

## 3. 缺失的格子已补上（T4）

“完整契约 + 普通（非 CORE）判定器”这一格用 T4 做了配对测量：重新生成 5 个完整契约、
round-0 冻结的 kernel 产物，用 CORE 闸门和一个从同一契约写出的普通模型驱动测试器
（`t4_stateful.py`，200 个随机场景）分别判定。结果两边都是 **0/5**；
普通测试器在每个产物上 200/200 检出同一个 handoff 违规。仪器校准：参考实现 0/50，
5 个标定变体全部被抓到。详见 `t4_cell.md`。

因此 2×2 的完整契约行是：visible 15/15、CORE round-0 9/15、普通判定器 9/15†、
修复后 15/15。† 的合成口径与限制见 `results_a.md`。对 T6，`experiments/exp_b` 已有
baseline P039 的普通测试器案例；T3 在 CORE 下 5/5，按饱和处理。

## 4. 结论（给论文的口径）

PCDS 不能写成“契约有效”。可写的是：

1. 完整契约单独把通过数 6→9，不显著，且效果任务相关（修好 syscall，没修好 kernel）；
2. 判定器（6 条隐藏测试）把 15/15 的可见通过打到 9/15；
3. 修复循环把 6 个 round-0 失败全部修好，是 15/15 的主要来源；
4. 探针/ASan/20 seed 不改变判定，只改变证据粒度——这正好支持“证书/证据”而不是“更多检查”的主张。
