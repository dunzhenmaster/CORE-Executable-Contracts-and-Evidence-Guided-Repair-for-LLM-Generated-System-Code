# 双编码一致性报告（第二轮）：E070–E079

## 1. 方法与口径

- **编码者 A**：`evidence_table_expanded.csv`（全文核对后的编码）。
- **编码者 B**：`evidence_table_coderB_snow2.csv`，**deepseek-v4-pro**（`CreateWorkflow` 的 `subagent_model`），独立上下文；只读 `second_coder_package_snow2.md` + `codebook_v1.1.md`。输入包这次**直接贴了全部允许值列表**。
- 工具：`python3 compute_coding_agreement.py --coder1 evidence_table_expanded.csv --coder2 evidence_table_coderB_snow2.csv`（11 字段，多标签按集合）。
- 范围：10 条（E070–E079）。B 交回 10 行、16 列、**全部 yes、零取值漂移**。

## 2. 裁决前一致性

| 字段 | 简单一致率 | kappa | 一致条数 |
|---|---|---|---|
| system_domain | 0.300 | 0.136 | 3/10 |
| generation_mode | 0.200 | 0.000 | 2/10 |
| tests_passed | 0.700 | -0.071 | 7/10 |
| runtime_manifestation | 0.300 | 0.222 | 3/10 |
| trigger_condition | 0.400 | 0.155 | 4/10 |
| technical_mechanism | 0.400 | 0.200 | 4/10 |
| generation_root_cause | 0.700 | 0.412 | 7/10 |
| test_escape_reason | 0.300 | 0.146 | 3/10 |
| detection_method | 0.200 | 0.101 | 2/10 |
| repair_type | 0.100 | 0.091 | 1/10 |
| confidence | 0.900 | 0.000 | 9/10 |

## 3. 分歧结构

### 3.1 域：B 把 7 条 GPU kernel 论文记成 `hardware_controller`

这是**合法取值**（不是漂移），但违反语料既有惯例（KernelBench、Contract-Grade 都记 `runtime`）。裁决保留 `runtime`，并把"加速器 kernel → runtime"写成 v1.7 候选规则。教训升级：输入包不仅要贴允许值，还要贴**本语料的域映射惯例**。

### 3.2 B 的强保守：机制 / 生成方式 / 修复类型大面积 `unknown`

- `generation_mode`：B 在 8 条填 `unknown`，A 按来源描述的 agentic 流程填 `iterative_agent`。这是"保守 vs 信息量"的取舍，不是事实冲突。
- `technical_mechanism`：B 在 5 条填 `unknown`（E070/E071/E073/E074/E077），A 由失败签名推断（subnormal → 假设正常范围；source transfer → 假设算子语义；over-generalization → 假设更宽适用面）。裁决在 E070/E071/E073/E074 保留 A，在 **E077 采纳 B 的 `unknown`**（"phase-specific" 不构成机制证据）。
- `repair_type`：B 全部 `unknown`，A 全部 `no_fix`（未修复）。沿用第一轮的 v1.7 候选口径。

### 3.3 增补型分歧（采纳 B 的并集/更细标签）

| ID | 字段 | 裁决 |
|---|---|---|
| E074 | runtime_manifestation | `wrong_output` → `wrong_output;performance_regression`（"semantically invalid **or unprofitable**"） |
| E075 | runtime_manifestation | `data_corruption` → `data_corruption;crash`（latent OOB：可能读到值、也可能在部署期 fault） |
| E075 | test_escape_reason | 并集加 `no_hidden_composition_test`（隔离 harness 不组合完整运行时） |
| E075 | trigger_condition | `different_configuration` → `composed_features`（需要与完整模型集成才暴露） |
| E077 | test_escape_reason | `state_not_observable_from_output` → `config_dependent_branch_never_covered`（按 serving phase 分支） |
| E078 | test_escape_reason | `test_oracle_too_weak` → `state_not_observable_from_output`（目标测试看不到状态安全性） |
| E073 | detection_method | `hidden_test` → `real_hardware`（跨平台在真实加速器上跑） |

### 3.4 维持 A（B 的分歧不采纳）

- `system_domain`：全部保留 `runtime`（GPU kernel 惯例）。
- `detection_method`：论文作者的对照/差分检查器 → `differential_testing`（E070/E071/E075/E077/E079）；taint 分析 → `static_analysis`（E078）；B 的 `hidden_test` 是过度归类。
- `trigger_condition`：E070/E071/E072/E073/E074 保留 `different_configuration`（subnormal / reduction order / 算子源 / IR 模式都不是并发或 CPU 变化）；B 的 `concurrent_interleaving`、`different_cpu`、`malformed_input` 不成立。
- `runtime_manifestation`：E071（reduction-order 差异是确定性的值错，不是 `nondeterministic_behavior`）、E073（`wrong_output`，B 的 unknown 过保守）、E077（`wrong_output`）、E078（`security_violation`，B 的 `silent_error` 是表现之一但不是主标签）、E079（`crash`）。
- `technical_mechanism`：E078 保留 `incorrect_ownership`（未受信的 healing 状态到达受保护操作）。
- `generation_root_cause`：E073/E079 保留 `wrong_environment_assumption`，E074 保留 `misunderstood_spec`（"把规则换成更宽的规则"符合 R13），B 的 unknown 过保守。

## 4. 裁决后一致性（裁决表 vs B 原始）

| 字段 | 简单一致率 | kappa | 一致条数 |
|---|---|---|---|
| system_domain | 0.300 | 0.136 | 3/10 |
| generation_mode | 0.200 | 0.000 | 2/10 |
| tests_passed | 0.700 | -0.071 | 7/10 |
| runtime_manifestation | 0.400 | 0.333 | 4/10 |
| trigger_condition | 0.500 | 0.286 | 5/10 |
| technical_mechanism | 0.500 | 0.265 | 5/10 |
| generation_root_cause | 0.700 | 0.412 | 7/10 |
| test_escape_reason | 0.600 | 0.512 | 6/10 |
| detection_method | 0.300 | 0.231 | 3/10 |
| repair_type | 0.100 | 0.091 | 1/10 |
| confidence | 0.900 | 0.000 | 9/10 |

## 5. 结论

1. **yes/no 与 confidence 高度一致**（10/10 yes；confidence 9/10），说明"是否 TERF"在这 10 条上可判定。
2. **机制/根因/逃逸** 的裁决后一致率 0.500 / 0.700 / 0.600（kappa 0.265 / 0.412 / 0.512），低于第一轮（0.842 / 0.842 / 0.842）。原因不是事实冲突，而是第二轮 coder B 的**强保守**（文本未明说即 unknown）与**域/仪器归属的惯例差异**。
3. 因此第二轮 10 条在论文里应作为"**单编码 + 第二编码复核、裁决保留信息更丰富标签**"的证据报告：机制与根因层的标签有文本支撑，但没有达到第一轮那样的独立一致。这一点已写入论文 §3.5 与 threats。
4. v1.7 候选规则新增：①加速器 kernel → `runtime` 域；②输入包必须贴"允许值 + 本语料惯例"；③`repair_type` 的 `no_fix` vs `unknown` 口径。
5. 逐条裁决见 `adjudication_worksheet_snow2.md`。
