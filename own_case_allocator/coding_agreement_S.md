# 双编码一致性报告：自建 scheduler 实验（P015–P024）

## 1. 方法与口径

- 编码者 A：`cases.csv`（T2 scheduler 的原始编码）。
- 编码者 B：`cases_coderB_scheduler.csv`。独立上下文，仅依据 `second_coder_package_S.md`（原始证据档案：隐藏套件逐行输出、逐项探针 `probe_edges.c` 的 23 项 PASS/FAIL、各产物 `sched_spawn/sched_exit/sched_run` 源码节选、探针 check 原始断言）与 codebook v1.1/v1.4 编码；编码前未接触 `cases.csv`、`run_log.md`、`runs/`、`harness/test_hidden.c`、`harness/probe_edges.c` 或任何论文草稿（B 已声明）。
- 工具：`python3 compute_coding_agreement.py --coder1 own_case_allocator/cases.csv --coder2 own_case_allocator/cases_coderB_scheduler.csv`（两表交集即 P015–P024）；比对 11 个字段（`terf_fit` 不参与）；多标签字段按标签集合比较，顺序与分隔符无关；Cohen's kappa 以排序后的标签集合作名义类别（沿用 E 系列与 P 系列口径）。
- 证据强度：10 条案例的故障在默认序列与 rng seed 1..50 上稳定复现，无崩溃、无挂死（ASan+UBSan 亦无 sanitizer 报告）。

**限制与模型归因（必须写进论文方法部分）**：编码者 B（二次编码）的实际模型 = **派发时的会话模型**，本批为 **deepseek-flash**（依据：`Agent` 工具的子代理跑在会话模型上、无法指定模型，本会话模型即 deepseek-flash，已用探针子代理实测确认）。编码者 A（一次编码）是生成该批的会话主代理，模型**未单独存档**；表内 `model_name=glm-5.3-flash` 记的是**被编码代码（生成产物）**的模型，属 case provenance，不是编码者 A 的模型。B 不是人类编码者，不等同正式双编码研究，且只看到 A 摘选的证据档案，存在证据选择偏差。（2026-10-15 更正：本文件一度记为"B = deepseek-v4-pro"。附：`cases_coderB_scheduler_v4pro.csv` 为 deepseek-v4-pro 上的**辅助复标**，不是本报告所用的 B 表。）

## 2. 一致性结果（裁决前）

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain | 1.000 | 1.000 | 10/10 |
| generation_mode | 1.000 | 1.000 | 10/10 |
| trigger_condition | 1.000 | 1.000 | 10/10 |
| detection_method | 1.000 | 1.000 | 10/10 |
| repair_type | 1.000 | 1.000 | 10/10 |
| confidence | 1.000 | 1.000 | 10/10 |
| generation_root_cause | 0.500 | 0.000 | 5/10 |
| technical_mechanism | 0.400 | 0.294 | 4/10 |
| test_escape_reason | 0.400 | 0.000 | 4/10 |
| runtime_manifestation | 0.100 | 0.000 | 1/10 |
| tests_passed | 0.000 | 0.000 | 0/10 |

## 3. 分歧结构分析

**分歧高度结构化，不是随机噪声**，可分成两类：

- **替换型（互相冲突）**：`technical_mechanism` 6 条（槽位 5 条 `incorrect_ownership` vs `state_machine_error`，P024 `state_machine_error` vs `missing_error_handling`）、`generation_root_cause` 5 条（`underspecified_requirement` vs `feature_isolation`）。这类是真正的定义边界争议。
- **增补型（一方是另一方的真子集）**：`runtime_manifestation` 9 条（B 各加 `silent_error` 或 `resource_leak`）、`test_escape_reason` 6 条（B 各加 `no_hidden_composition_test`）、`tests_passed` 10 条（B 加 `compilation`）。这类不涉及事实冲突，是"标注粒度/口径"差异。

**kappa 退化说明**：`generation_root_cause`、`runtime_manifestation`、`test_escape_reason`、`tests_passed` 的 kappa = 0.000，都源于**编码者 A 在这些字段上使用了单一取值**（`underspecified_requirement` / `wrong_output` / `visible_tests_too_narrow` / `visible_test`），预期一致率等于观察一致率，kappa 在该情形下无信息量（v1.4 R7）。报告这些字段必须以简单一致率为主。

**本轮与 P 系列的差别**：P 系列的分歧集中在机制/根因的**事实归属**（哪条证据算哪个机制），本轮机制层的分歧集中在 **codebook 缺口**——`incorrect_ownership` 在 v1.1 只有取值没有定义；R3a/R3b 在"留白 + 需组合触发"上重叠。两轮都指向同一结论：机制/根因层必须把边界写死。

## 4. 与 P 系列对比

| 数据集 | technical_mechanism 裁决前 kappa | generation_root_cause 裁决前 kappa | 性质 |
|---|---|---|---|
| P001–P014（T1 allocator） | 0.235 | 0.012 | 机制/根因定义边界争议 |
| P015–P024（T2 scheduler，本表） | 0.294 | 0.000（A 单取值退化） | codebook 缺口（未定义取值 + 规则重叠）+ 标注粒度 |

两轮**共同的可报告结论**：一手 case 的编码困难不在证据（两轮 B 在只看原始证据、无标签的情况下，事实层描述都与 A 吻合），而在 codebook 的机制/根因定义边界。新增本轮的第二个发现：**双层规则重叠**（R3a 与 R3b 同时成立）与**未定义取值**（`incorrect_ownership`）会各自独立地压低一致性，二者都需要在使用前写死。

## 5. 裁决

逐条裁决见 [adjudication_worksheet_S.md](./adjudication_worksheet_S.md)。据此：

- `generation_root_cause`（槽位 5 条）采纳 B 的 `feature_isolation`（补 R3 优先级规则）；
- `runtime_manifestation`（优先级 4 条）采纳 B 的 `silent_error`（并集）；
- `technical_mechanism` 维持 A（`incorrect_ownership` / `state_machine_error`），边界由新规则 R9 写死；
- `runtime_manifestation`（槽位 5 条）维持 A 的 `wrong_output`（R8 字面判据）；
- `test_escape_reason` 维持 A（R11：区分"无隐藏测试"与"隐藏测试遮蔽"）；
- `tests_passed` 维持 A 的 `visible_test`（R10：只列有信息量的门）。
- codebook 增加 v1.5 补充（R8–R12，共 5 条）。

## 6. 裁决后状态

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain / generation_mode / trigger_condition / detection_method / repair_type / confidence | 1.000 | 1.000 | 10/10 |
| generation_root_cause | 1.000 | 1.000 | 10/10 |
| runtime_manifestation | 0.500 | 0.359 | 5/10 |
| technical_mechanism | 0.400 | 0.294 | 4/10 |
| test_escape_reason | 0.400 | 0.000 | 4/10 |
| tests_passed | 0.000 | 0.000 | 0/10 |

裁决后未收敛的 4 个字段里，除 `technical_mechanism`、`runtime_manifestation` 的槽位类外**全部是增补型**（B 的标签集 ⊋ A 的）：B 的表按 v1.5 之前编码、保留作独立性记录，不追溯修改；这与 P 系列"`test_escape_reason` 遗留 3 条增补型"的处理一致（R5）。`technical_mechanism` 是本轮唯一未收敛的替换型字段，成因是 codebook 缺口（R9 已补），预期后续编码者按 v1.5 可对齐。

## 7. 下一阶段建议

1. 正式投稿前由**真人**第二编码者按 codebook v1.5 复核 P 系列与 S 系列，并把 v1.5 规则回灌到 E 系列的争议条目。
2. 报告口径：同时给出"裁决前 kappa / 简单一致率"、"裁决规则"与"裁决后一致率"，并对三个 kappa 退化的字段显式说明（v1.4 R7）。
3. **工具改进（进入 CORE harness 设计）**：隐藏套件的测试函数应累积全部失败而不是首错即返——本轮 run1–run3 的槽位复用故障被优先级失败遮蔽，是 R11 的直接来源；修复后"逐项探针"可从编码必备工具降为交叉校验工具。
4. 扩量（T3 syscall_abi / T4 并发）前先冻结 v1.5，新增案例一律按 v1.5 双编码。
