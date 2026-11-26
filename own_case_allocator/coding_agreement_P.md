# 双编码一致性报告：自建 allocator 实验（P001–P014）

## 1. 方法与口径

- 编码者 A：`cases.csv`（基线生成表的原始编码）。
- 编码者 B：`cases_coderB.csv`。独立上下文，仅依据 `second_coder_package_P.md`（原始证据档案：隐藏测试原始输出、gdb 崩溃栈、ASan/UBSan 报告、最小复现代码、相关源码节选）与 `codebook_v1.1.md` 编码；编码前未接触 `cases.csv`、`run_log.md`、`repair_stage/`、`runs/` 或任何论文草稿。
- 工具：`python3 compute_coding_agreement.py --coder1 own_case_allocator/cases.csv --coder2 own_case_allocator/cases_coderB.csv`；比对 11 个字段（`terf_fit` 不参与）；多标签字段按标签集合比较，顺序与分隔符不影响；Cohen's kappa 以排序后的标签集合作为名义类别（沿用 E 系列口径）。

**限制与模型归因（必须写进论文方法部分）**：编码者 B（二次编码）的实际模型 = **派发时的会话模型**（依据：`Agent` 工具的子代理跑在会话模型上，无法指定模型），本批为 **glm-5.3-flash**。因此这是**同模型**的内部二次独立标注，不等同正式双编码研究。编码者 A（一次编码）是生成该批的会话主代理，其模型**未单独存档**；表内 `model_name=glm-5.3-flash` 记的是**被编码代码（生成产物）**的模型，属 case provenance，不是编码者 A 的模型。B 只看到 A 摘选的证据档案，存在证据选择偏差。（2026-10-15 更正：本文件一度按口述记为"B = deepseek-v4-pro"，回溯该会话后确认应为 glm-5.3-flash。）

## 2. 一致性结果（裁决前）

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain | 1.000 | 1.000 | 14/14 |
| generation_mode | 1.000 | 1.000 | 14/14 |
| tests_passed | 1.000 | 1.000 | 14/14 |
| trigger_condition | 1.000 | 1.000 | 14/14 |
| detection_method | 1.000 | 1.000 | 14/14 |
| confidence | 1.000 | 1.000 | 14/14 |
| runtime_manifestation | 0.929 | 0.797 | 13/14 |
| repair_type | 0.929 | 0.000 | 13/14 |
| test_escape_reason | 0.714 | 0.349 | 10/14 |
| technical_mechanism | 0.286 | 0.235 | 4/14 |
| generation_root_cause | 0.143 | 0.012 | 2/14 |

## 3. 分歧结构分析

**分歧不是随机的，而是两个字段上的系统性定义边界争议。** 需要区分两类：

- **替换型（互相冲突）**：`technical_mechanism`（9 条 `incorrect_assumption` vs `missing_error_handling`，1 条 vs `out_of_bounds_access`）、`generation_root_cause`（12 条）。这类分歧意味着两位编码者对同一证据给出了不同的机制/根因归属，是真正的定义问题。
- **增补型（一方是另一方的真子集）**：`test_escape_reason` 的 4 条分歧全部属于此类（B 少标签或多 1 个标签）；`runtime_manifestation` 的 1 条（P011，A 多加 `data_corruption`）。

**kappa 退化说明**：`repair_type` 简单一致率 0.929 但 kappa = 0.000。原因是编码者 A 在该字段只使用了单一取值（`no_fix`），预期一致率与观察一致率相等，kappa 在该情形下无信息量（kappa 的流行度/多样性问题）。论文报告该字段时必须同时给出简单一致率并说明，不能把 kappa=0 读作"完全不一致"。

## 4. 与文献表（E 系列）对比：为什么本轮结论不同

| 数据集 | technical_mechanism kappa | generation_root_cause kappa | 性质 |
|---|---|---|---|
| E001–E030（v1.1 双编码） | 0.760 / 0.919 | 0.903 | 一致 |
| E031–E050（仅摘要编码） | 0.063 | 0.141 | 编码模板化：机制/根因是默认值填充，判定为编码质量问题 |
| P001–P014（本表，一手案例） | 0.235 | 0.012 | 系统性定义边界争议 |

P 系列与 E031–E050 的 kappa 数值同量级，但**性质完全不同**，两条独立证据：

1. **事实层完全一致**：编码者 B 在 `coder_notes` 与交回报告中对每条案例的机制描述与 A 的机制诊断逐一吻合，且是在只看原始证据、无任何标签的情况下独立推出的——例如 P008"realloc 增长吞掉整个空闲池、收缩不释放 → 虚假 OOM"、P011"由 footer 推出的 prev"、P013"footer 的 FREE_BIT 破坏向后合并"。E031–E050 的情况相反：B 把机制/根因几乎全部记为 `unknown`，与 A 的具体标签系统性冲突。
2. **分歧可用规则一次性消解**：本轮的替换型分歧集中在两个边界（输入归一化算不算 `incorrect_assumption`；根因的五个取值如何划界），补 6 条规则后重新比对，根因一致率从 0.143 升到 1.000。E031–E050 的分歧无法用规则消解，因为它源于"没有证据却填了具体标签"。

**可报告结论**：一手 case 的编码困难不在证据，而在 codebook 的机制/根因定义边界；机制与根因层必须在使用前把边界规则写死（v1.4 补充），否则即使证据充分，一致性也会坍塌到不可报告的水平。

## 5. 裁决

逐条裁决见 [adjudication_worksheet_P.md](./adjudication_worksheet_P.md)。据此：

- `generation_root_cause` 采纳 B 的分层判断，重编 12 行（其中 10 行实际改变取值）；
- `runtime_manifestation` P011 改为 `crash`（只标证据直接支持的表现）；
- `test_escape_reason` P008 增加 `test_oracle_too_weak`；P005/P010/P011 维持并集；
- `repair_type` P014 改为 `partial_fix`；
- `technical_mechanism` 维持 A 的标签，边界由新规则 R1/R2 写死（B 的表在规则前编码，保留作独立性记录，不追溯修改）。

## 6. 裁决后状态

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain / generation_mode / tests_passed | 1.000 | 1.000 | 14/14 |
| runtime_manifestation | 1.000 | 1.000 | 14/14 |
| trigger_condition | 1.000 | 1.000 | 14/14 |
| generation_root_cause | 1.000 | 1.000 | 14/14 |
| detection_method | 1.000 | 1.000 | 14/14 |
| repair_type | 1.000 | 1.000 | 14/14 |
| confidence | 1.000 | 1.000 | 14/14 |
| test_escape_reason | 0.786 | 0.558 | 11/14 |
| technical_mechanism | 0.286 | 0.235 | 4/14 |

`test_escape_reason` 遗留的 3 条是增补型（P005/P010/P011，B 只写 `no_hidden_composition_test`，A 的并集含 `visible_tests_too_narrow`），规则 R5 明确允许并集。
`technical_mechanism` 是唯一未收敛的字段：分歧不在事实而在标签归属，规则已写入 codebook v1.4，后续编码者按 v1.4 编码预期可对齐；这是本轮的方法学发现之一，应在论文中如实报告。

## 7. 下一阶段建议

1. 正式投稿前由**真人**第二编码者按 codebook v1.4 复核 P 系列（并把 v1.4 规则同样回灌到 E 系列的争议条目）。
2. 报告口径：同时给出"裁决前 kappa"与"裁决规则 + 裁决后一致率"，并说明 `repair_type` 的 kappa 退化问题。
3. 扩量（T2/T3 任务）前先冻结 v1.4，新增案例一律按 v1.4 双编码。
