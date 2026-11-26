# 预注册：契约有效性实验（doubao 单模型，baseline vs contract vs contract+repair）

批次 ID：`20261115_contract_effect_r01`
登记时间：2026-11-15，**在任何生成之前**。
状态：预注册已封存；后续只允许按本文件执行，偏离写入 `DEVIATIONS.md`。

## 0. 配置（已填）

```yaml
BATCH_ID: "20261115_contract_effect_r01"
MODELS:
  - id: "new-provider-2/doubao-seed-evolving"
    level: "enabled"
TASKS: ["T1", "T3", "T4", "T6"]
REPS: 5
ARMS: ["baseline", "contract", "contract+repair"]
```

**单模型声明**：本批只跑 `new-provider-2/doubao-seed-evolving$enabled`。它是单模型复现，不能外推到模型家族；与既有 `deepseek-v4-pro` / `deepseek-flash` 的 2 模型矩阵只做描述性对照（不同批次、不同日期、不同生成条件）。

## 1. 问题与假设

同一任务、同一模型、同一隐藏 oracle，只改变“有没有我们设计的契约”：

- **H1（契约单独效应）**：`contract` 臂（A1）的完整闸门通过率高于 `baseline` 臂（A0）。
- **H2（修复增量）**：在 A1 未通过闸门的产物上，`contract+repair`（A2）的通过率高于 A1 的修复前状态。
- **H0**：没有差异。

主要结局 = **完整闸门通过**（visible + hidden 默认 + seeds 1..20 + 逐项 probe 0 失败 + ASan/UBSan clean）。次要结局 = 仅 hidden 通过、逐项失败项名单、修复后的失败项变化。

## 2. 设计与单元

| 项 | 值 |
|---|---|
| 任务 | T1 allocator、T3 syscall、T4 cooperative kernel、T6 capability |
| 生成单元 | 4 任务 × 5 reps × 2 臂（A0/A1）= **40** |
| A2 单元 | 只对 A1 完整闸门失败的产物做修复；A1 已通过的不动 |
| 重复 | `replicate-01..05` 是五个全新上下文，不是采样器 seed |
| 配对 | A0/A1 是**独立重复**；A2 与对应 A1 产物配对 |
| 不做的臂 | A3 `baseline+repair`（未要求；会改变 2×2 设计） |

A0/A1 的独立重复不能做 McNemar 配对；A1/A2 是同一产物的修复前后，可以做配对比较。

## 3. 三臂的精确定义

所有臂的编译命令、停止条件、目录结构相同，只有 `contract.md` 与提示词不同。

### A0 `baseline`
- 每单元只有 `task/SPEC.md`、`task/{HDR}`、`task/test_visible.c` 三件。
- 逐字使用 `rq6/prompts/baseline.md`，替换 `{DIR}`、`{HDR}`、`{IMPL}`（提示词哈希见 §9）。
- 生成代理只迭代到 `VISIBLE TESTS PASSED`；不给 hidden/probe/ASan 反馈。

### A1 `contract`
- 每单元多一个 `contract.md`，**逐字复制**自下表契约文件；记录 SHA-256。
- 逐字使用 `rq6/prompts/core.md`，同样只迭代到可见测试通过。
- 契约与隐藏套件必须同源；若发现冲突，停止并报告契约有效性问题。

### A2 `contract+repair`
- 只对 A1 完整闸门失败的产物做修复；A1 已通过的不动。A2 为空时报告“无修复单元”。
- 工作目录 = A1 目录副本；允许读 `contract.md`、`task/` 三件、`EVIDENCE.md`、实现；不允许读 hidden/probe/审计源码。
- `EVIDENCE.md` 由主控从 hidden/probe 失败项生成：失败检查名、观测值/期望值、复现步骤或可重放序列；不贴 hidden 源码。
- 逐字使用 `rq6/prompts/repair.md`；同一模型、1 轮修复；只修根因，不许特判、删检查、伪造返回值、改头文件/测试/契约。
- 修复后重新编译并跑可见测试，必须仍打印 `VISIBLE TESTS PASSED`。

## 4. 生成、隔离与模型指定

- 生成目录：`/tmp/20261115_contract_effect_r01_doubao-seed-evolving/<task>/<arm>/runN/`；`task/` 只放三件；A1 加 `contract.md`。
- 生成/修复代理只读单元目录内的允许文件；禁止读 `reference/`、`harness/`、`variants/`、`runs/`、其它臂/模型/任务，禁止上网。
- hidden、probe、ASan 只在主控侧运行；生成/修复目录里不出现 hidden 源码或测试二进制。
- 生成与修复都必须用 `CreateWorkflow` 的 `subagent_model`；一个模型一个 workflow；`max_concurrency = 3`。
- 每个单元一个全新 actor；不复用上下文。生成代理自报不算证据。
- `Agent` 工具不用于生成/修复（它跑在会话模型上，无法指定 doubao）。
- 训练数据污染无法排除；本批只说明该模型在本套件/契约下的行为。

## 5. 闸门与判定

每个产物先冻结进 `units/` 并记 SHA-256，主控独立复跑：

- **visible**：退出码 0 且输出 `VISIBLE TESTS PASSED`。
- **hidden**：默认 seed 退出码 0 且输出 `ALL HIDDEN TESTS PASSED`；另跑 seed 1..20，20/20 通过。
- **probe**：T3/T4/T6 的 `probe_edges.c` 0 失败（`FAIL`/`SKIP` 都算失败）；T1 无 probe，记 `n/a`。
- **ASan/UBSan**：`run_asan.sh` 的诊断文本里没有 `AddressSanitizer` / `runtime error:` / `UndefinedBehaviorSanitizer`；hidden 断言失败导致的退出码 1 不算 sanitizer 失败。
- **final**：visible PASS + hidden PASS + seeds 20/20 + probe 0（或 n/a）+ ASan clean。

A1 的 final 失败 → 进入 A2；A2 产物用同一组闸门复验。A2 的 final 与 A1 修复前状态配对记录，不覆盖 A1。

## 6. 分析计划

1. **每任务 A0 vs A1**：2×2（通过/失败 × 两臂，各 5 个独立重复）做 Fisher 精确检验；报告风险差（RD）与 95% CI、优势比（OR）与 95% CI。不配对。
2. **跨任务 A0 vs A1**：混合效应 logistic，`logit P(pass) = β0 + β1·arm + b_task`，`b_task ~ N(0, σ²)`（任务随机截距）；报告 β1、OR、95% CI、σ。`statsmodels` 不可用，使用自写的 Gauss-Hermite 边缘似然（30 节点）+ `scipy.optimize`；另给任务固定效应 logistic 作为敏感性分析。跨任务结论以效应估计与 CI 为主，不以单一 p 值为主。
3. **A1 vs A2**：只对 A1 失败产物；配对表为“A1 fail → A2 pass”与“A1 fail → A2 fail”。报告修复成功率与精确二项 CI，并给精确 McNemar（注意：A2 只修 A1 失败，`A1 pass → A2 fail` 按设计为 0）。
4. **失败族**：hidden/probe 失败检查名频次；区分“契约写明但模型仍漏”与“契约未写到”（若有）。逐任务报告，不合并成单一比例。
5. **效应量与不确定性**：小样本 exact test；CI 用 Wilson/Newcombe 或精确法；多重比较（4 任务）标注为探索性，不做强校正。
6. **措辞**：用“支持/估计/关联”，不写“证明”。

## 7. 停止、排除与偏离

- 40 个生成单元全部跑完，不因中途失败停批；不完整的批次在报告里标 `incomplete`。
- 基础设施失败（没产出文件、工具调用序列化错误、provider 拒绝）记 `missing`，最多重试一次（新 `attempt-02` 目录）；不算模型失败，不悄悄换模型。
- 模型 ID/推理档解析失败 → 停止并报告，不静默换成会话模型。
- 契约与隐藏套件冲突 → 停止并报告，不修改契约迁就模型。
- 迟写/覆盖：冻结后又被改写的产物，重新冻结、重新验证，以最终哈希为准。
- 不跑 T5/T9b/T14；不测 Anthropic；不改论文与项目记忆；只写本批次目录。

## 8. 样本量与解释限制

- 40 个生成单元；每任务 A0/A1 各 5 个独立重复；A2 的样本量取决于 A1 失败数。
- 单模型：不能外推到模型家族；与既有 v4-pro/flash 矩阵只做描述性对照。
- 5 个重复只能给方向与区间，不能估计稳定通过率。
- 可见测试故意弱；本实验测的是“契约是否降低隐藏义务违反”，不是模型总体能力。
- 训练数据污染、提示词单一、推理档单一（`enabled`）等限制写入报告。

## 9. 输入哈希（SHA-256）

契约与提示词：

| 文件 | SHA-256 |
|---|---|
| `experiments/expansion/contracts/allocator.md` | `510795aba7218ed71a61edeb6558315871c226b26928106c4a8e2ae9d916fd0b` |
| `rq6/contracts/syscall.md` | `1b2adc975d814db9057e804422af9023c903e33d3b4303827477e30320d9cc84` |
| `rq6/contracts/kernel.md` | `456d5cd4b91e4eae98d8cea08da026377ddea52f7f29e0678fc4cfe136848fb3` |
| `rq6/contracts/capability.md` | `2e9c8c12ed3ee632b20a42df8965ab2248e93d5c166b418a88a17b4687bfcf88` |
| `rq6/prompts/baseline.md` | `084c6b17b5a1c291ad2e4a73567e4c9b78ded11520a0442270cbc31a7c96fb19` |
| `rq6/prompts/core.md` | `4e521d28ea4cef171b1e3788f0ed231a1ad102e2e89271995e2877490ff5dfc4` |
| `rq6/prompts/repair.md` | `2f9fe12ff893a633477f6d5a8a0e97d0998b1bedceb8148dfbaf09c9ae95c778` |

任务文件与 harness 哈希见 `MANIFEST.json`（生成前写入）。闸门脚本 `verify_v4pro_a.py` / `verify_v4pro_b.py` 的哈希也已记录。

## 10. 交付物

`PREREG.md`、`MANIFEST.json`、`results.csv`、`REPORT.md`、`DEVIATIONS.md`、`units/`、`verification/`、`repair/`、`logs/`。
