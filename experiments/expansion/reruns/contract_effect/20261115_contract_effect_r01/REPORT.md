# 契约有效性实验报告（doubao 单模型）

批次：`20261115_contract_effect_r01`
模型：`new-provider-2/doubao-seed-evolving$enabled`（**单模型复现，不能外推到模型家族**）
任务：T1 allocator、T3 syscall、T4 cooperative kernel、T6 capability
臂：A0 baseline、A1 contract、A2 contract+repair
重复：每模型×任务×臂 5 个独立上下文

## 0. 结论

- **40/40 生成单元产出实现，40/40 通过可见测试**（生成代理自报；主控复验后 40/40 visible PASS）。
- **A0 baseline：3/20 通过完整闸门；A1 contract：20/20 通过；A2：无修复单元**（A1 全过，按预注册不硬造修复）。
- 契约单独效应非常大：合计风险差 **+0.85**（95% CI +0.58 到 +0.95），Fisher p = **2.57e-08**；逐任务 T1 p=0.0079、T3 p=0.0476、T4 p=0.0079、T6 p=0.167。
- A1 20/20 导致**完全分离**：未惩罚的 logistic（含任务随机截距的混合效应模型）MLE 不存在，OR 发散；报告为“不可估”，并用 Firth 惩罚固定效应给出有限敏感性估计 OR ≈ 205 [9.2, 4577]（仅作量级参考）。
- A0 的 3/20 与 2026-11-15 早先 doubao 全量薄提示面板在这四个任务上的 3/20 干净产物**总数一致**（逐任务分布不同：早先 T1 1、T3 0、T4 0、T6 2；本批 T1 0、T3 1、T4 0、T6 2）。
- 所有 A0 失败项都能对应到契约写明的义务；**没有观察到契约未写到的失败**。
- 静态防泄漏检查：A1 与参考实现相似度最高 0.286；没有 hidden 检查名泄漏；没有额外文件；20 个 A1 产物 SHA 全不同；task 文件与 contract 哈希全部未改。

## 1. 配置（已填）

```yaml
BATCH_ID: "20261115_contract_effect_r01"
MODELS:
  - id: "new-provider-2/doubao-seed-evolving"
    level: "enabled"
TASKS: ["T1", "T3", "T4", "T6"]
REPS: 5
ARMS: ["baseline", "contract", "contract+repair"]
```

单模型：本批没有跑第二个模型。与既有 `deepseek-v4-pro` / `deepseek-flash` 的对照只作描述（不同批次、不同日期、不同生成条件）。不能把这批结果外推到“doubao 模型家族”或“所有模型”。

## 2. 设计与臂

- **A0 baseline**：每单元只有 `task/SPEC.md`、`task/{HDR}`、`task/test_visible.c`；逐字使用 `rq6/prompts/baseline.md`。
- **A1 contract**：同一目录 + 逐字复制的 `contract.md`（T1 `experiments/expansion/contracts/allocator.md`；T3/T4/T6 `rq6/contracts/*.md`）；逐字使用 `rq6/prompts/core.md`。
- **A2 contract+repair**：只对 A1 完整闸门失败产物做 1 轮修复；逐字使用 `rq6/prompts/repair.md`；EVIDENCE 来自 hidden/probe 失败项 + 主控写的复现器。A1 已通过的不动。
- 生成：4 任务 × 5 重复 × 2 臂 = **40 个独立单元**；每单元一个全新 actor；同一模型；`max_concurrency` 请求 3，机器上限实际 2。
- 生成 workflow：`dwfrun-d4eec61e-9b28-448d-80cd-9e78da365bc9`；40/40 产出；1h17m、2,991,948 tokens、81 steps；无 missing、无重试。
- A2：**无修复单元**，没有启动修复 workflow（不是漏跑）。

A0/A1 是独立重复，不做配对；A2 与对应 A1 产物配对，但因 A1 全过而为空。

## 3. 闸门与冻结

主控在 workflow terminal 之后冻结，再独立复跑：

- visible：退出码 0 且 `VISIBLE TESTS PASSED`。
- hidden：默认 seed + seed 1..20 全部 `ALL HIDDEN TESTS PASSED`。
- probe：T3/T4/T6 的 `probe_edges.c` 0 个 `FAIL`/`SKIP`；T1 无 probe（n/a）。
- ASan/UBSan：诊断文本无 `AddressSanitizer` / `runtime error:` / UBSan；hidden 断言失败的退出码 1 不算 sanitizer 失败。
- final：以上全部通过，且 task 三件与 contract 的 SHA-256 与输入一致。

40 个单元：**40 visible PASS、0 missing、0 build fail、0 task/contract 篡改**。冻结产物在 `units/doubao/<task>/<arm>/replicate-0N/attempt-01/`，SHA-256 在 `MANIFEST.json`。

## 4. 主结果

### 4.1 每任务每臂（完整闸门）

| 任务 | A0 baseline | A1 contract | A2 contract+repair（最终） |
|---|---:|---:|---:|
| T1 allocator | 0/5 | 5/5 | 5/5 |
| T3 syscall | 1/5 | 5/5 | 5/5 |
| T4 concurrency | 0/5 | 5/5 | 5/5 |
| T6 capability | 2/5 | 5/5 | 5/5 |
| **合计** | **3/20** | **20/20** | **20/20** |

A2 列 = A1 已通过 + A2 修好；因为 A2 为空，最终与 A1 相同。

### 4.2 A0 的失败形态

| 任务 | 失败数 | 主要失败项 |
|---|---:|---|
| T1 | 5/5 | `edge_cases: malloc(0) should return NULL` 5/5；rep3 另 `alignment: aligned_alloc returned NULL`、`aligned_lifecycle: live block content corrupted`，seed 17 hang |
| T3 | 4/5 | `privilege: SYS_LIMIT shrank the capacity below the staged size` 4/5；探针 `limit_below_staged_rejected` 4/5；rep1 干净 |
| T4 | 5/5 | `condvar_wait_signal` 4/5、`condvar_broadcast_and_order` 2/5；rep1 另 `basic_mutual_exclusion: k_join outside a step` + sanitizer；rep3 hidden 默认过但 seed 9/20 失败、探针 3 项失败 |
| T6 | 3/5 | rep1/2 sanitizer-only NULL 崩溃；rep4 `destroy_invalidates_handles`（P039 同型）+ 3 项探针；rep3/5 干净 |

### 4.3 A1

20/20 全部通过 hidden 默认 + 20/20 seed + probe 0 + ASan clean；没有 A1 失败项，所以没有 A2。

## 5. 契约单独效应（A0 vs A1）

独立重复，按任务做 Fisher 精确检验；合计行只作描述（任务组合会支配合计）。

| 任务 | A0 | A1 | 风险差 (95% CI) | OR (95% CI) | Fisher p |
|---|---:|---:|---|---|---:|
| T1 | 0/5 | 5/5 | +1.00 [+0.39, +1.00] | 121.00 [2.02, 7259.72] | 0.00794 |
| T3 | 1/5 | 5/5 | +0.80 [+0.19, +0.96] | 33.00 [1.06, 1023.62] | 0.0476 |
| T4 | 0/5 | 5/5 | +1.00 [+0.39, +1.00] | 121.00 [2.02, 7259.72] | 0.00794 |
| T6 | 2/5 | 5/5 | +0.60 [+0.03, +0.88] | 15.40 [0.56, 425.55] | 0.167 |
| **合计** | **3/20** | **20/20** | **+0.85 [+0.58, +0.95]** | **205.00 [9.89, 4247.71]** | **2.57e-08** |

OR 使用 Haldane 0.5 校正；0/5 与 5/5 的格子是分离的，OR 与 CI 非常宽，只作方向/量级参考。

### 5.1 跨任务模型

预注册的混合效应 logistic：`logit P(pass) = β0 + β1·arm + u_task`，`u_task ~ N(0, σ²)`。

- **完全分离**：A1 20/20、A0 3/20。未惩罚的固定/随机截距 logistic MLE 不存在，OR 发散；**不报告不可解释的有限 OR**。
- Firth 惩罚固定效应（任务哑变量）敏感性：OR ≈ **205.1** [9.2, 4576.8]（近似 Wald；仅作量级参考）。
- 任务分层 Cochran–Mantel–Haenszel：χ² = **27.38**，p = **1.67e-07**。
- 跨任务主证据是逐任务 Fisher、风险差与任务分层 CMH；混合效应模型在本数据上不可估，这本身是“契约臂没有失败”的结果。

### 5.2 基线复现

本批 A0 3/20 与早先 doubao 全量薄提示面板在 T1/T3/T4/T6 上的 3/20 干净产物总数一致；逐任务分布不同（早先 T1 1、T3 0、T4 0、T6 2；本批 T1 0、T3 1、T4 0、T6 2）。5 个重复只能给方向，不能把这 3/20 当成稳定通过率。

## 6. 修复增量（A1 vs A2）

**A2 为空**：A1 contract 20/20 全部通过完整闸门，按预注册“只对 A1 未通过隐藏闸门的产物做修复”，没有修复单元。因此：

- 修复成功率 = 不可估（分母为 0）。
- `contract+repair` 最终 = A1 = **20/20**，但这是“没有需要修复的产物”，不是“修复器有效”。
- 不硬造修复单元，也不把 A1 的通过算成修复的功劳。

## 7. 失败模式

- A0 的失败全部落在契约写明的义务上：
  - T1：零尺寸分配（clause 2）、非法对齐（clause 3）、活块重叠/内容损坏（clause 4）。
  - T3：`SYS_LIMIT` 不得缩到已暂存字节以下（§14-15）。
  - T4：条件变量 signal 后等待者必须等锁释放、broadcast 唤醒全部、FIFO 顺序（§6.9-§6.11）；join 的步进上下文（§3/§14）。
  - T6：销毁/撤销失效的永久性（§8）、NULL 指针 + len>0 的范围检查（§2.2）。
- **没有观察到契约未写到的失败**；也没有“契约与隐藏套件冲突”的情况。
- A1 没有失败项，因此没有“契约写明但模型仍漏”的 A1 案例。

## 8. 完整性与防泄漏检查

- task 三件与 `contract.md` 的 SHA-256 与输入一致：**0 个篡改**。
- A1 产物与套件参考实现的文本相似度 0.03–0.286（最高 T3 rep5 0.286）；没有复制参考实现的迹象。
- A1 产物中没有 hidden 测试的检查名（只有 `alignment`、`privilege` 这类同时出现在契约/头文件里的通用词）；T4/T6 无命中。
- 每个冻结单元只有实现、task 三件、contract；没有额外文件。
- 20 个 A1 产物与 20 个 A0 产物 SHA 全部互不相同；没有重复产物。
- 实现中没有系统分配器/线程/原子操作调用（grep 命中的是 test_visible 或注释）。
- 隔离是**指令级**的：生成目录在 `/tmp`，提示禁止读其它目录；我们没有文件系统沙箱，不能证明某个 agent 从未搜索外部目录。上述静态检查排除了最明显的泄漏，但这是限制，不是形式化保证。

## 9. 与既有 2 模型矩阵的描述性对照

既有矩阵（`experiments/expansion/MATRIX.md`）在这四个任务上的数：

| 任务 | v4-pro A0 / CORE r0 / final | flash A0 / CORE r0 / final | doubao A0 / A1 / A2 |
|---|---|---|---|
| T1 | 0/5 / 5/5 / 5/5 | 0/5 / 3/5 / 5/5 | 0/5 / 5/5 / 5/5 |
| T3 | 0/5 / 4/5 / 5/5 | 0/5 / 5/5 / 5/5 | 1/5 / 5/5 / 5/5 |
| T4 | 0/5 / 4/5 / 5/5 | 1/5 / 0/5 / 5/5 | 0/5 / 5/5 / 5/5 |
| T6 | 2/5 / 4/5 / 5/5 | 5/5 / 4/5 / 5/5 | 2/5 / 5/5 / 5/5 |
| **合计** | **2/20 / 17/20 / 20/20** | **6/20 / 12/20 / 20/20** | **3/20 / 20/20 / 20/20** |

- 三个模型的 A0 都明显低于契约臂；doubao 的 A0 与 flash/v4-pro 同量级。
- doubao 的 A1（20/20）高于 v4-pro CORE r0（17/20）与 flash CORE r0（12/20）；但这是**不同批次、不同日期、不同生成条件**，且既有 r0 的部分失败已由后续修复补上。不能据此说“doubao 比 v4-pro 更懂契约”。
- 既有矩阵的 final 都是 20/20（修复后）；本批 A2 为空，不能与“修复后 20/20”直接等同。

## 10. 限制

1. **单模型**：只有 doubao；不能外推到模型家族，也不能排名。
2. **5 个重复**：逐任务 5 vs 5；Fisher 的 p 与 OR 的 CI 都很宽，尤其 T6 p=0.167。
3. **完全分离**：A1 20/20 使未惩罚 logistic（含混合效应）不可估；Firth 只是一个有限敏感性估计，不是“真实 OR”。
4. **契约 = oracle**：A1 拿到的是隐藏套件同源的完整契约；效应是“契约交付”的效应，包含“把边缘规则写清楚”和“提示更长/更具体”两部分，不能拆开。
5. **可见测试故意弱**：本实验测的是隐藏义务违反，不是总体编码能力。
6. **指令级隔离**：没有文件系统沙箱；静态检查未发现泄漏，但不能形式化证明。
7. **训练数据污染**无法排除；任务套件未公开发布，但不能证明模型没见过类似模式。
8. 没有 A3 `baseline+repair`、没有人工编码、没有改论文。

## 11. 文件

- `PREREG.md`：预注册（生成前）。
- `MANIFEST.json`：模型、提示词/契约/任务/harness 哈希、workflow run ID、40 个冻结产物的 SHA。
- `results.csv`：40 行 A0/A1 逐单元结果。
- `results_repair.csv`：空表（A2 无修复单元）。
- `ANALYSIS.md`：逐任务 Fisher、RD/OR、分离处理、失败族。
- `REPORT.md`：本文件。
- `DEVIATIONS.md`：偏离记录。
- `units/doubao/...`：40 个冻结产物 + task/contract 副本。
- `verification/doubao/...`：visible/hidden/seed/probe/ASan 原始 stdout/stderr。
- `repair/`：A2 空（`units.json=[]`），加证书复现器源码（未使用）。
- `logs/verify_batch.log`：主控闸门的逐单元输出。
- 脚本：`setup_batch.py`、`make_generation_workflow.py`、`verify_batch.py`、`build_repair.py`、`make_repair_workflow.py`、`analyze_contract_effect.py`。

## 12. 可粘贴摘要（10–15 行）

```
契约有效性实验（doubao 单模型，20261115_contract_effect_r01）
模型：new-provider-2/doubao-seed-evolving$enabled；任务 T1/T3/T4/T6；每格 5 个独立重复。
A0 baseline 3/20；A1 contract 20/20；A2 contract+repair 无修复单元（A1 全过），最终 20/20。
逐任务 A0→A1：T1 0/5→5/5，T3 1/5→5/5，T4 0/5→5/5，T6 2/5→5/5。
合计风险差 +0.85（95% CI +0.58..+0.95），Fisher p=2.57e-08。
逐任务 Fisher：T1 0.0079，T3 0.0476，T4 0.0079，T6 0.167（4 个任务未校正，探索性）。
A1 20/20 造成完全分离：未惩罚混合效应 logistic 的 MLE/OR 不可估；Firth 固定效应 OR≈205 [9.2, 4577]，仅作量级参考。
A0 失败族：T1 malloc(0)/对齐；T3 SYS_LIMIT 缩到已暂存以下；T4 condvar signal/broadcast/order；T6 NULL 崩溃与 P039 同型永久性。
所有 A0 失败都能对应到契约写明的义务；未发现契约未写到的失败，也未发现任务/契约被篡改。
防泄漏静态检查：A1 与参考实现相似度最高 0.286；无 hidden 检查名泄漏；无额外文件；40 个产物 SHA 全不同。
A0 3/20 与早先 doubao 薄提示面板的 3/20 总数一致（逐任务分布不同），支持基线可复现。
A2 为空是预注册协议的结果，不是修复实验的成功；“修复增量”在本批不可估。
单模型、5 个重复、契约即 oracle、指令级隔离——不能外推到模型家族，也不能排名。
结论：在这批任务/契约/模型上，契约交付把完整闸门通过率从 3/20 估计到 20/20；效应很大但存在完全分离，无法给出有限 OR。
```
