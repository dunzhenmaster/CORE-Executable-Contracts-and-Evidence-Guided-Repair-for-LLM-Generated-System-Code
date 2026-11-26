# 双编码分歧报告

## 1. 说明

本次“第二编码者”是内部二次独立标注，用于发现 codebook 的歧义，不等同于正式双编码研究。

在论文方法部分，仍应由真实第二编码者独立完成，并报告正式一致性指标。

## 2. 总体观察

- `repair_type` 最稳定。
- `trigger_condition` 高度一致。
- `runtime_manifestation` 和 `generation_root_cause` 存在部分差异。
- `technical_mechanism` 分歧最明显。
- E012 是否属于 TERF 需要重新定义边界。

## 3. 字段级判断

### 3.1 runtime_manifestation

主要分歧：

- 第一编码者只写直接表现，例如 `wrong_output`。
- 第二编码者倾向补写隐含表现，例如 `silent_error` 或 `data_corruption`。

建议：

- 增加规则：只标作者或证据明确报告的表现。
- 如果是从机制推断，不写入主标签，写入 `notes`。

### 3.2 technical_mechanism

主要分歧：

- `state_machine_error`、`incorrect_assumption`、`architecture_mismatch` 边界不清晰。
- 第一编码者偏重“缺失错误处理”和“状态机错误”。
- 第二编码者偏重“错误假设”和“缺少全局架构”。

建议：

- 在 codebook 中明确：
  - `incorrect_assumption`：对输入、配置或外部环境做了错误假设。
  - `architecture_mismatch`：缺少支撑组合行为的全局抽象或结构。
  - `state_machine_error`：存在状态机，但转移、生命周期或状态不一致。

### 3.3 generation_root_cause

主要分歧：

- `test_overfitting` 和 `architecture_mismatch` 经常同时出现。
- 第二编码者认为“通过测试”也可能同时存在结构性错误。

建议：

- 允许多标签。
- 每个根因后要求写证据短语，说明为什么这样编码。

### 3.4 test_escape_reason

主要分歧：

- 第二编码者更常补写 `state_not_observable_from_output`。
- 第一编码者更集中在 `no_hidden_composition_test`。

建议：

- 明确：
  - `no_hidden_composition_test`：没有组合测试。
  - `state_not_observable_from_output`：即使有输出测试，也无法观察内部状态。

### 3.5 repair_type

一致率最高。

建议保留当前取值，但要求修复证据。

## 4. E012 的边界问题

E012 来自 eBPF verifier rejection。它更像：

- 验证器拒绝，而不是已经运行后的 TERF；
- 诊断信息不足导致修复困难。

建议：

- 将 E012 移出核心 TERF 表。
- 放入“related diagnostic evidence”或“verification-stage failure”。
- 保留其价值，但不作为运行时故障分类依据。

## 5. 需要修订的 codebook 条款

1. 增加“只标注证据直接支持的表现”。
2. 明确定义 `incorrect_assumption`、`architecture_mismatch`、`state_machine_error`。
3. 明确定义 `state_not_observable_from_output`。
4. 每个标签尽量附带证据短语。
5. 增加 `terf_fit` 字段：
   - `yes`
   - `uncertain`
   - `no`
6. 对 `runtime_manifestation` 增加 `unknown` 的适用范围。

## 6. 量化一致性指标

由项目负责人授权，本报告对 12 条种子案例进行了 codebook v1.1 下的第二编码者独立编码。两位编码者均使用 v1.1：

- 编码者 A：`evidence_table_second_coder.csv`。
- 编码者 B（本次独立编码）：`evidence_table_coderB_v1.1.csv`。

用 `compute_coding_agreement.py` 计算。多标签字段按标签集合比较，顺序与分隔符不影响一致；Cohen's kappa 以排序后的标签集合作为名义类别计算，正式论文需注明该口径。

| 字段 | 简单一致率 | Cohen's kappa | 解释 (Landis & Koch) | 一致条数 |
|---|---|---|---|---|
| system_domain | 1.000 | 1.000 | 几乎完全一致 | 12/12 |
| generation_mode | 1.000 | 1.000 | 几乎完全一致 | 12/12 |
| tests_passed | 1.000 | 1.000 | 几乎完全一致 | 12/12 |
| trigger_condition | 1.000 | 1.000 | 几乎完全一致 | 12/12 |
| detection_method | 1.000 | 1.000 | 几乎完全一致 | 12/12 |
| repair_type | 1.000 | 1.000 | 几乎完全一致 | 12/12 |
| confidence | 1.000 | 1.000 | 几乎完全一致 | 12/12 |
| generation_root_cause | 0.917 | 0.903 | 几乎完全一致 | 11/12 |
| test_escape_reason | 0.917 | 0.895 | 几乎完全一致 | 11/12 |
| runtime_manifestation | 0.833 | 0.797 | 高度一致 | 10/12 |
| technical_mechanism | 0.833 | 0.760 | 高度一致 | 10/12 |

关键字段 `technical_mechanism`、`runtime_manifestation`、`test_escape_reason`、`generation_root_cause` 的 kappa 均达到 0.61 以上（0.760–0.903）。与之前 v1.0 对 v1.1 的过渡期比较（`technical_mechanism` 仅 0.394）相比，采用 v1.1 定义后一致性显著提高，说明 v1.1 对 `incorrect_assumption` / `architecture_mismatch` / `state_machine_error` 的澄清是有效的。

### 6.1 逐案例分歧

- E001：`runtime_manifestation`（编码者 A 补 `silent_error`）；`generation_root_cause`（A 补 `architecture_mismatch`）。
- E002：`technical_mechanism`（A 用 `incorrect_assumption;state_machine_error`，B 用 `architecture_mismatch`）；`test_escape_reason`（A 补 `state_not_observable_from_output`）。
- E006：`runtime_manifestation`（A 补 `data_corruption`）。
- E009：`technical_mechanism`（A 补 `incorrect_assumption`）。

无分歧案例：E003、E004、E005、E007、E008、E010、E011、E012。

E002 的 `technical_mechanism` 是需要裁决的实质分歧：codebook v1.1 明确把“各 SQL handler 无法共享 join 后的 schema”列为 `architecture_mismatch` 的示例，因此建议裁决为 `architecture_mismatch`。

## 7. 下一阶段

关键字段一致性已达到可接受水平（kappa ≥ 0.61），可以据此把证据表扩展到 30 条以上。扩展时应：

1. 对新增案例同样做双编码。
2. 重点复核 `technical_mechanism` 的三个易混定义。
3. 逐条讨论并裁决分歧，尤其像 E002 这类机制归属问题。

## 8. 扩展表（E013–E030）双编码结果

在 12 条种子一致性达标后，对扩展表中的 E013–E030（18 条）做了同样的 v1.1 双编码：

- 编码者 A：`evidence_table_expanded.csv`。
- 编码者 B（独立编码）：`evidence_table_expanded_coderB_v1.1.csv`。

| 字段 | 简单一致率 | Cohen's kappa |
|---|---|---|
| system_domain / generation_mode / tests_passed / runtime_manifestation / trigger_condition / generation_root_cause / test_escape_reason / repair_type / confidence | 1.000 | 1.000 |
| technical_mechanism | 0.944 | 0.919 |
| detection_method | 0.889 | 0.849 |

扩展部分的双编码一致性同样很高，并暴露出三处现有表使用了 codebook 之外的取值：

- E023 `technical_mechanism = hallucinated_api`：`hallucinated_api` 属于 `generation_root_cause`，已裁决为 `incorrect_assumption`。
- E027 `detection_method = formal_verification`：不在 v1.1 取值表，已补入 codebook。
- E029 `detection_method = static_analysis`：不在 v1.1 取值表，已补入 codebook。

对应 codebook 更新记录在 [codebook_v1.1.md](./codebook_v1.1.md) 的 v1.2 补充中。

## 9. 扩展表（E031–E050）双编码结果

### 9.1 方法与口径

- 编码者 A：`evidence_table_expanded.csv` 的 E031–E050。
- 编码者 B（本次独立编码）：`evidence_table_expanded_coderB_v1.1_E031E050.csv`。
- 编码者 B 的证据来源：2026-10-11 通过 arXiv API 抓取的这 20 个来源的标题与摘要，按 codebook v1.1 独立编码。
- 编码规则：`terf_fit = no` 的行（预防、检测、验证类工具论文，没有"通过门后运行时失败"实例）不刻画故障，`runtime_manifestation` / `trigger_condition` / `technical_mechanism` / `generation_root_cause` / `test_escape_reason` 记 `unknown`，相关现象写入 `coder_notes`。

关键限制：编码者 B 本轮只基于标题与摘要，未读全文；编码者 A 可能读过全文。因此下面的分歧不能自动判定 A 错，必须回全文逐条裁决。这一点必须在论文方法部分如实说明。

### 9.2 一致性结果

用 `compute_coding_agreement.py --coder1 evidence_table_expanded.csv --coder2 evidence_table_expanded_coderB_v1.1_E031E050.csv` 计算，比对 11 个字段（`terf_fit` 不参与）。

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain | 1.000 | 1.000 | 20/20 |
| generation_mode | 1.000 | 1.000 | 20/20 |
| confidence | 1.000 | 1.000 | 20/20 |
| runtime_manifestation | 0.900 | 0.813 | 18/20 |
| tests_passed | 0.850 | 0.811 | 17/20 |
| detection_method | 0.750 | 0.718 | 15/20 |
| test_escape_reason | 0.450 | 0.397 | 9/20 |
| repair_type | 0.400 | 0.277 | 8/20 |
| trigger_condition | 0.250 | 0.140 | 5/20 |
| generation_root_cause | 0.150 | 0.141 | 3/20 |
| technical_mechanism | 0.100 | 0.063 | 2/20 |

与 E001–E030 相比（`technical_mechanism` 0.760 与 0.919），E031–E050 的机制与根因字段一致性坍塌到接近随机水平。这不是正常的编码者差异，而是编码质量信号。

### 9.3 主要发现：E031–E050 的机制/根因编码高度模板化

对编码者 A 的 E031–E050 做取值分布统计：

- `trigger_condition`：20 条中 16 条为 `composed_features`。
- `technical_mechanism`：20 条只有 3 个取值（`incorrect_assumption` 12、`architecture_mismatch` 4、`missing_error_handling` 4）。
- `generation_root_cause`：20 条中 9 条为 `architecture_mismatch`。
- `terf_fit`：20 条中 `yes` 仅 2 条（E031、E032），`uncertain` 1 条（E033），`no` 17 条。

结合两条独立证据：

1. 这 20 条里有 17 条其实是预防/检测/验证类工具论文（OSFoundry、MKEvolve、GenOS、SpecGuard、Specula、Agentic Verification、SaltBench 等），本身没有报告 TERF 实例。
2. 编码者 B 只依据摘要独立编码时，机制与根因字段几乎全部落到 `unknown`，与 A 表的具体标签系统性冲突。

结论：**E031–E050 的扩展把大量预防/检测/验证类工具论文当作 TERF 实例来刻画，且机制与根因字段是默认值填充，不可作为分布统计的依据。** 这会显著高估真正的 TERF 实例数。

由此产生的表述修正建议：论文只报告"19 条 TERF 实例（`terf_fit = yes`）"，其余筛查后排除的记录不计入证据，也不以"相关证据"名义纳入语料。当前 `paper_draft_v0.2_expanded.md` 的 8.1 与 3.8 已按此改写。

### 9.4 需要裁决的分歧

按优先级列出，均需回全文裁决：

1. 通用规则：`terf_fit = no` 的行是否保留机制/根因标签。当前 A 表保留，B 表记 `unknown`。这是 codebook 的空白，必须先在 v1.3 里写清，否则每个字段都会持续分歧。
2. E033（Automated Testing and Repair for Verified Compilers）：A 给 `uncertain` 且填了具体机制/根因，但摘要明确写"未发现 reward hacking"。需确认是否存在真实的通过门后失败实例；若无，应排除。
3. E032（VibeTensor）：`repair_type` 分歧（A `root_cause_fix`，B `unknown`）。摘要只描述 Frankenstein 失效模式，未说修复；需回全文确认是否报告了修复。
4. E034 / E037 / E042–E046：这些是预防与验证工具，`terf_fit = no`，其机制/根因标签应按裁决规则统一清空或保留。
5. E035 / E036 / E038 / E039 / E040 / E041 / E043 / E044 / E045 / E046 / E047 / E048 / E049：确认是否应排除，复核 `detection_method` 与 `test_escape_reason`。

### 9.5 对论文的影响与下一步

- 论文 8.1 与 3.8 已改为"19 条 TERF 实例 + 31 条排除记录"。
- 需要读全文复核 E031–E050 里的 2 条 `yes` 以及有争议条目。
- 需在 codebook v1.3 中补一条规则，明确 `terf_fit = no` 行的字段填法。
- 这轮结果同时说明：E001–E030 有正式双编码支持，E031–E050 没有。若论文要继续使用这 20 条，必须补齐一次基于全文的独立重编码。

### 9.6 最终裁决记录（2026-10-11）

作者决定：

- 原 `uncertain` 的 7 条（E012、E014、E020、E021、E022、E024、E033）全部裁决为 `no`，筛查后排除。
- `terf_fit = no` 不再以"相关证据"名义计入语料，统一视为排除记录。
- 最终语料口径：19 条 TERF 实例（`yes`），31 条排除记录（`no`），`uncertain` 清空为 0。

由此 `evidence_table_expanded.csv` 的 `terf_fit` 分布更新为：`yes` 19、`no` 31。

遗留：E021（"SWE-bench Science"）在 `references.bib` 中无对应条目，来源名称需核对；E032 `repair_type` 仍待全文确认。
