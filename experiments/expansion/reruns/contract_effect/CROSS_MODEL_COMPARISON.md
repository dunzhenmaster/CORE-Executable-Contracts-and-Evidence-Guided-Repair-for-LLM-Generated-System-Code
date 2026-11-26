# 契约实验跨模型对比（T1/T3/T4/T6，A0 baseline vs A1 contract）

共 **8 个面板**：6 个 2026-11-15/16 的 `contract_effect` 批次 + 2 个 DeepSeek 早期
expansion 面板（v4-pro、flash）。六套新批次共用同一套任务三件套、逐字契约、隐藏套件与
gate，已逐文件核对：`harness` 哈希与仓库当前文件**全部一致**；契约哈希同为
T1 `510795ab…`、T3 `1b2adc97…`、T4 `456d5cd4…`、T6 `2e9c8c12…`。

> 注意：本表是**描述性跨批次对比**。批次日期、provider、推理档位与隔离层级不同，
> 不能把差异归因于单一因素。MiniMax/Qwen 的隔离是 weak（仅提示词约束、同机 root），
> 其数字应打折解读；其余为 workflow 生成（`CreateWorkflow` 子代理，隔离目录）。

## 0. DeepSeek 说明（为什么单独标为 legacy）

DeepSeek **跑过这四个任务**，但不在 2026-11-15/16 的 `contract_effect` 批次里，而在
更早的 **2026-10-30 expansion 矩阵**（7 任务 × 2 臂 × 5 上下文）和 **2026-10-17 RQ6**
归档中。本表把两个 DeepSeek 模型按同四任务子集并入，臂映射为：

| expansion 术语 | 本表臂 | 说明 |
|---|---|---|
| baseline | A0 | 薄提示词，3 件套 |
| CORE round 0 | A1 | 加 contract.md，未修复 |
| CORE final | A2 | round 0 + 修复（**最多 2 轮**） |

来源与差异：v4-pro 取 `results_v4pro_A/B.csv` 与 `MATRIX.md`；flash 的 T3/T4/T6 来自
RQ6 归档、T1 来自 expansion 阶段 3。契约文件与当前完全同哈希；旧批次没有记录逐文件
harness 哈希，只能按“同一仓库 harness 文件”推断一致。**A2 允许 2 轮修复**，与本批
新面板的一轮 A2 不同，故 DeepSeek 只作 legacy 参考，并入主表但不与一轮 A2 直接比。

## 1. 逐面板 × 任务通过数（gate = visible+hidden+20 seeds+probe+ASan）

| 面板 | 臂 | T1 allocator | T3 syscall | T4 concurrency | T6 capability | 合计 |
|---|---|---|---|---|---|---|
| GLM 5.3 flash | A0 | 0/5 | 0/5 | 0/5 | 3/5 | 3/20 |
| GLM 5.3 flash | A1 | 3/5 | 5/5 | 4/5 | 5/5 | 17/20 |
| GLM 5.3 flash | A2 | 5/5 | 5/5 | 4/5 | 5/5 | 19/20 |
| Kimi K2.8 preview | A0 | 0/5 | 0/5 | 1/5 | 0/5 | 1/20 |
| Kimi K2.8 preview | A1 | 4/5 | 2/5 | 1/5 | 3/5 | 10/20 |
| Kimi K2.8 preview | A2 | 5/5 | 5/5 | 3/5 | 5/5 | 18/20 |
| doubao-seed-evolving | A0 | 0/5 | 1/5 | 0/5 | 2/5 | 3/20 |
| doubao-seed-evolving | A1 | 5/5 | 5/5 | 5/5 | 5/5 | 20/20 |
| doubao-seed-evolving | A2 | 5/5 | 5/5 | 5/5 | 5/5 | 20/20 |
| gpt-6.1-sol | A0 | 4/5 | 0/5 | 3/5 | 5/5 | 12/20 |
| gpt-6.1-sol | A1 | 5/5 | 5/5 | 5/5 | 5/5 | 20/20 |
| gpt-6.1-sol | A2 | 5/5 | 5/5 | 5/5 | 5/5 | 20/20 |
| MiniMax-M3.1-Flash | A0 | 0/5 | 0/5 | 0/5 | 4/5 | 4/20 |
| MiniMax-M3.1-Flash | A1 | 5/5 | 5/5 | 3/5 | 3/5 | 16/20 |
| MiniMax-M3.1-Flash | A2 | 5/5 | 5/5 | 4/5 | 5/5 | 19/20 |
| Qwen4-Max | A0 | 0/5 | 1/5 | 0/5 | 5/5 | 6/20 |
| Qwen4-Max | A1 | 2/5 | 5/5 | 2/5 | 5/5 | 14/20 |
| Qwen4-Max | A2 | 4/5 | 5/5 | 5/5 | 5/5 | 19/20 |
| DeepSeek V4 Pro (expansion 2026-10-30) | A0 | 0/5 | 0/5 | 0/5 | 2/5 | 2/20 |
| DeepSeek V4 Pro (expansion 2026-10-30) | A1 | 5/5 | 4/5 | 4/5 | 4/5 | 17/20 |
| DeepSeek V4 Pro (expansion 2026-10-30) | A2 | 5/5 | 5/5 | 5/5 | 5/5 | 20/20 |
| DeepSeek Flash (RQ6 + expansion 2026-10-17/30) | A0 | 0/5 | 0/5 | 1/5 | 5/5 | 6/20 |
| DeepSeek Flash (RQ6 + expansion 2026-10-17/30) | A1 | 3/5 | 5/5 | 0/5 | 4/5 | 12/20 |
| DeepSeek Flash (RQ6 + expansion 2026-10-17/30) | A2 | 5/5 | 5/5 | 5/5 | 5/5 | 20/20 |

## 2. 契约单独效应（A0 → A1，逐任务 Fisher 精确，非配对）

| 面板 | T1 p | T3 p | T4 p | T6 p | 合计 A0→A1 | 合计 Fisher p |
|---|---|---|---|---|---|---|
| GLM 5.3 flash | 0.1667 | 0.007937 | 0.04762 | 0.4444 | 3→17 (n=20) | 1.939e-05 |
| Kimi K2.8 preview | 0.04762 | 0.4444 | 1 | 0.1667 | 1→10 (n=20) | 0.003342 |
| doubao-seed-evolving | 0.007937 | 0.04762 | 0.007937 | 0.1667 | 3→20 (n=20) | 2.57e-08 |
| gpt-6.1-sol | 1 | 0.007937 | 0.4444 | 1 | 12→20 (n=20) | 0.003276 |
| MiniMax-M3.1-Flash | 0.007937 | 0.007937 | 0.1667 | 1 | 4→16 (n=20) | 0.00036 |
| Qwen4-Max | 0.4444 | 0.04762 | 0.4444 | 1 | 6→14 (n=20) | 0.02564 |
| DeepSeek V4 Pro (expansion 2026-10-30) | 0.007937 | 0.04762 | 0.04762 | 0.5238 | 2→17 (n=20) | 3.358e-06 |
| DeepSeek Flash (RQ6 + expansion 2026-10-17/30) | 0.1667 | 0.007937 | 1 | 1 | 6→12 (n=20) | 0.111 |

## 3. 跨面板汇总（描述性）

| 面板 | A0 baseline | A1 contract | 增量 | A2 contract+repair | A2 修复单元 | 隔离 |
|---|---|---|---|---|---|---|
| GLM 5.3 flash | 3/20 (15%) | 17/20 (85%) | +14 | 19/20 | 3 | workflow (tool-enforced) |
| Kimi K2.8 preview | 1/20 (5%) | 10/20 (50%) | +9 | 18/20 | 10 | workflow |
| doubao-seed-evolving | 3/20 (15%) | 20/20 (100%) | +17 | 20/20 | 0 | workflow |
| gpt-6.1-sol | 12/20 (60%) | 20/20 (100%) | +8 | 20/20 | 0 | workflow |
| MiniMax-M3.1-Flash | 4/20 (20%) | 16/20 (80%) | +12 | 19/20 | 4 | weak (prompt-only) |
| Qwen4-Max | 6/20 (30%) | 14/20 (70%) | +8 | 19/20 | 6 | weak (prompt-only) |
| DeepSeek V4 Pro (expansion 2026-10-30) | 2/20 (10%) | 17/20 (85%) | +15 | 20/20 | 3 | workflow (CreateWorkflow subagents) |
| DeepSeek Flash (RQ6 + expansion 2026-10-17/30) | 6/20 (30%) | 12/20 (60%) | +6 | 20/20 | 8 | workflow |

## 4. 读法

- **A1 在 4/6 个新批次达到 17–20/20**（doubao/gpt-6.1-sol 20/20、GLM 17/20、MiniMax 16/20）；
  Kimi 只有 10/20、Qwen 14/20。契约不是“万能”：Kimi 的 T4 1/5、Qwen 的 T1 2/5 与 T4 2/5
  说明契约臂本身仍可能大量失败，尤其当模型较弱或不按契约实现时。
- **A0 差异很大**：doubao 与 GLM 的 baseline 几乎全灭（3/20、3/20），
  gpt-6.1-sol 12/20，MiniMax 4/20，Qwen 6/20，Kimi 1/20；DeepSeek v4-pro 2/20、flash 6/20。
  说明“薄提示词下基线有多强”是模型特性，不是常数。
- **DeepSeek 已有同四任务数据（legacy）**：v4-pro A0 2/20 → A1 17/20 → A2 20/20（修复 3/3）；
  flash A0 6/20 → A1 12/20 → A2 20/20（修复 8/8）。**flash 有两个负向格子**：
  T4 A1 0/5 低于 A0 1/5，T6 A1 4/5 低于 A0 5/5；修复后都到 5/5。
  这直接说明“契约单独”和“契约+修复流水线”不能混为一谈；flash 的合并 Fisher p=0.111（不显著），
  v4-pro p=3.36e-6。
- **天花板效应普遍存在**：T6 capability 在 doubao/gpt-6.1-sol/Qwen 的 A0 已达 5/5，
  GLM 3/5、Kimi 0/5、MiniMax 4/5；因此面板间比较“契约增量”时，
  T6 的差值对基线强的模型天然更小。
- **T3 syscall 是区分度最高的任务**：八个面板的 A0 都是 **0–1/5**；A1 除 Kimi（2/5）
  外全部 **4–5/5**。Fisher 在 GLM/doubao/gpt-6.1-sol/MiniMax/Qwen/v4-pro/flash 七个面板上
  名义显著（0.0079–0.0476），Kimi 0.444 是唯一例外。
- **A2 最终态（A1 通过保留 + 修复覆盖）**：GLM 19/20、Kimi 18/20、doubao 20/20、
  gpt-6.1-sol 20/20、MiniMax 19/20、Qwen 19/20；DeepSeek v4-pro/flash 都是 20/20（legacy，最多 2 轮修复）。
  进入修复的单元数差别很大：GLM 3、Kimi 10、doubao 0、gpt-6.1-sol 0、MiniMax 4、Qwen 6、v4-pro 3、flash 8；
  **doubao/gpt-6.1-sol 的 A2 等于 A1，不是修复器有效**。新批次修复单元的成功率：GLM 2/3、Kimi 8/10、
  MiniMax 3/4、Qwen 5/6。

## 5. 本对比能支持 / 不能支持

**能支持**：在四个任务、八个模型面板（6 个新批次 + 2 个 DeepSeek legacy）、n=5/格、统一 oracle 下，
契约显著提高隐藏义务通过率这一**方向**总体稳定；
“契约暴露/消除薄提示词未写义务”的机制在各面板的 A0→A1 失败族里一致出现。

**不能支持**：面板之间的**高低排序**，也不能把 DeepSeek legacy 的 A2（最多 2 轮修复）
与新面板的一轮 A2 直接比较。批次日期、provider、推理档位、隔离层级（weak vs workflow）
与 A2 分母都不同；MiniMax/Qwen 的弱隔离尤其可能让基线被提示词外的上下文影响。
也不能把 A2 的差异解释为“修复器能力”：A1 已全过的面板没有修复机会。

## 6. 数据来源

| 面板 | 批次目录 | 结果表 | A1 全过? |
|---|---|---|---|
| GLM 5.3 flash | `20261115_contract_effect_glm53flash_r01` | `results.csv` | no |
| Kimi K2.8 preview | `20261115_contract_effect_kimi_r01` | `results.csv` | no |
| doubao-seed-evolving | `20261115_contract_effect_r01` | `results.csv` | yes |
| gpt-6.1-sol | `20261116_contract_effect_gpt61sol_r01` | `results.csv` | yes |
| MiniMax-M3.1-Flash | `20261116_contract_effect_mm_r01` | `results_generation.csv` | no |
| Qwen4-Max | `20261116_contract_effect_qwen4_r01` | `results.csv` | no |
| DeepSeek V4 Pro (expansion 2026-10-30) | `experiments/expansion` | `MATRIX.md + results_v4pro_A/B.csv` | no |
| DeepSeek Flash (RQ6 + expansion 2026-10-17/30) | `rq6 + experiments/expansion` | `MATRIX.md + rq6/results.csv + results_flash_C.csv` | no |
