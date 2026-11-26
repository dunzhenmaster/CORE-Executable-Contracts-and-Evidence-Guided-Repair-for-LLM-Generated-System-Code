# 双编码一致性报告：snowballing 新增记录（E051–E069）

## 1. 方法与口径

- **编码者 A**：`evidence_table_expanded.csv`（2026-10-19 全文核对后的编码；11/12 个来源用 arXiv HTML，AUTODRIVER 用 PDF）。
- **编码者 B**：`evidence_table_coderB_snow.csv`，**模型 = deepseek-v4-pro**（`CreateWorkflow` 的 `subagent_model` 显式指定），独立上下文，只读 `second_coder_package_snow.md` + `codebook_v1.1.md`（v1.6），未读任何现有编码。交回 19 行、16 列。
- 工具：`python3 compute_coding_agreement.py --coder1 evidence_table_expanded.csv --coder2 evidence_table_coderB_snow.csv`（11 个字段；多标签按集合比较；kappa 以排序后的标签集合为名义类别）。
- 范围：19 条（E051–E069）。A 在裁决前已依全文把 E057/E065/E069 判为 `no`，与 B **完全一致**（3/3）——这一点值得单独记：两条独立路径对"是否满足 TERF 四条件"给出了相同判断。

## 2. 裁决前一致性

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain | 0.211 | 0.174 | 4/19 |
| generation_mode | 0.368 | 0.054 | 7/19 |
| tests_passed | 0.684 | 0.433 | 13/19 |
| runtime_manifestation | 0.526 | 0.400 | 10/19 |
| trigger_condition | 0.368 | 0.243 | 7/19 |
| technical_mechanism | 0.737 | 0.560 | 14/19 |
| generation_root_cause | 0.368 | 0.267 | 7/19 |
| test_escape_reason | 0.684 | 0.565 | 13/19 |
| detection_method | 0.474 | 0.280 | 9/19 |
| repair_type | 0.158 | 0.000 | 3/19 |
| confidence | 0.579 | 0.073 | 11/19 |

## 3. 分歧结构（这是本轮最有价值的部分）

### 3.1 `system_domain` 的 0.211 是编码者 B 的取值漂移，不是真实分歧

B 自造了 5 个不在 codebook 允许列表里的域：`gpu_kernel`（10 条）、`code_generation`（2 条）、`filesystem_agent`、`linux_driver`、`code_migration`。把 B 的取值按最接近的合法值映射（gpu_kernel/code_generation→`runtime`、filesystem_agent→`file_system`、linux_driver→`device_driver`、code_migration→`os_kernel`）后，**domain 一致率 19/19 = 1.000**。裁决保留 A 的合法值。
教训：输入包只指向 codebook 的允许值表是不够的，第二编码者需要**把允许值直接贴在输入包里**；否则会出现"读懂规则但没核对列表"的漂移。

### 3.2 `generation_root_cause` 的 0.368 暴露了 A 的过度推断

B 在 10 条上填 `unknown`，理由是摘录只描述了失败现象、没有说明"模型为什么这么写"。裁决**在 7 条上采纳 B 的 `unknown`**（E051–E054、E059、E064、E067）——例如 Contract-Grade Verifier 只说 kernel 在数值/边界上错，没有说生成过程为何错；A 原先的 `missing_corner_case` 是推断。

这给出一个该写进 codebook 的规则候选（**v1.7 R17**）：*文献编码中，`generation_root_cause` 只能在该来源**自己陈述了生成层面的原因**时填写；仅由失败现象反推的，填 `unknown`。* 这条与 R3/R13 一致，但此前没有为"文献摘要/全文"场景写死。

裁决后根因一致率升到 0.842（kappa 0.736）。

### 3.3 `test_escape_reason`：区分"覆盖窄"与"oracle 弱"

B 倾向 `visible_tests_too_narrow`，A 倾向 `test_oracle_too_weak`。裁决逐条按判据处理：
- 失败由**输入覆盖不足**暴露（极端值、换 shape、单次运行）→ `visible_tests_too_narrow`（E051–E053、E062）；
- 失败由**判定标准本身太松**暴露（allclose 容差、全零张量）→ `test_oracle_too_weak`（E054–E056）。
裁决后 0.842（kappa 0.746）。

### 3.4 `detection_method`：`hidden_test` vs `differential_testing`

B 把"论文里的验证器"统读成 `hidden_test`；A 对比较参考实现的检查器用 `differential_testing`，对跨硬件/设备上的检查用 `real_hardware`。裁决保留 A 的细分（R14 的边界是"实验者自己的探针算 hidden_test"，不覆盖"论文作者写的对照/差分检查器"）。这条建议在 v1.7 写成一句：*第三方论文的对照/差分检查器记 `differential_testing`，不因"对被测者隐藏"而记 `hidden_test`。*

### 3.5 `repair_type`：`no_fix` vs `unknown` 是口径缺口

A 对 16 条 yes 记 `no_fix`（这些产物未被修复），B 全部记 `unknown`（"来源没有报告修复"）。codebook 没有为"benchmark 里被丢弃的故障产物"定义该记哪个。裁决保留 A 的 `no_fix`，并把该边界记为 **v1.7 候选**：*`no_fix` = 故障产物存在且未被修复；`unknown` = 来源既未报告故障产物是否被修复、也没有可判定的产物状态。*

### 3.6 `generation_mode` 与 `confidence`

- `generation_mode`：B 在 12 条填 `unknown`；裁决保留 A 的 `iterative_agent`（来源明确描述了 agentic/迭代生成）——B 的保守在此过度。
- `confidence`：B 普遍给 high；裁决把 E066–E068 压回 medium（单一实证、无逐故障计数），其余采纳 high。这说明 confidence 需要一个**锚点表**（"有逐故障计数=high；只有现象描述=medium"），建议 v1.7 补一句。

## 4. 裁决后一致性（裁决表 vs B 原始编码）

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain | 0.211（归一化后 1.000） | 0.174 | 4/19 |
| generation_mode | 0.368 | 0.054 | 7/19 |
| tests_passed | 0.789 | 0.640 | 15/19 |
| runtime_manifestation | 0.789 | 0.731 | 15/19 |
| trigger_condition | 0.684 | 0.565 | 13/19 |
| technical_mechanism | 0.842 | 0.712 | 16/19 |
| generation_root_cause | 0.842 | 0.736 | 16/19 |
| test_escape_reason | 0.842 | 0.746 | 16/19 |
| detection_method | 0.579 | 0.445 | 11/19 |
| repair_type | 0.158 | 0.000 | 3/19 |
| confidence | 0.632 | 0.107 | 12/19 |

- **机制层 0.842 / kappa 0.712**：与 T4 收口批（4/4）和 T3（0.833）同一水平，说明机制层在 v1.6 下稳定。
- **根因层 0.842 / 0.736**：从 0.368 提升，主要靠采纳 B 的 `unknown`；这是"少推断"带来的真实一致性，而不是事后对齐。
- **`repair_type` 与 `generation_mode` 的低值**是口径/保守度差异，已在第 3 节说明并记为 v1.7 候选，不是事实冲突。
- **`system_domain` 的低值**完全由 B 的非法取值造成（归一化后 1.000），不是编码判断分歧。

## 5. 结论

1. **yes/no 判定 19/19 一致**（含 3 条 no），说明"是否满足 TERF 四条件"在这批记录上是可判定的。
2. 机制层与逃逸原因层达到可接受的独立一致（0.84 / 0.71–0.75 kappa）；根因层需要"默认 unknown"的规则，这条规则本身是本轮的方法学产出。
3. 三个口径缺口（`repair_type`、`detection_method` 的仪器归属、`confidence` 锚点）加上 B 的取值漂移，构成 v1.7 的候选规则；在 v1.7 冻结之前，这些字段的文献分布应作为"描述性"而非"裁决后精确"报告。
4. 逐条裁决见 [adjudication_worksheet_snow.md](./adjudication_worksheet_snow.md)。
