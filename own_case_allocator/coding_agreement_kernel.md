# 双编码一致性报告：自建 deterministic cooperative kernel 实验（P031–P036）

## 1. 方法与口径

- 编码者 A：`cases.csv`（T4 一次编码，glm-5.3-flash 批次）。
- 编码者 B：`cases_coderB_kernel.csv`。**模型 = deepseek-v4-pro**（经 `CreateWorkflow` 的 `subagent_model` 显式指定）。独立上下文，仅依据 `second_coder_package_kernel.md`（原始证据档案：隐藏套件逐行输出、41 项探针 `probe_edges.c` 的逐项结果、各产物 `k_cond_*` 源码节选、探针 check 原始断言）与 codebook v1.5 编码；交回时声明未接触 `cases.csv`、任何 `run_log.md`、harness 源码或论文草稿。
- 工具：`python3 compute_coding_agreement.py --coder1 own_case_allocator/cases.csv --coder2 own_case_allocator/cases_coderB_kernel.csv`；比对 11 个字段（`terf_fit` 不参与）；多标签按集合比较；Cohen's kappa 以排序后的标签集合为名义类别。
- 证据强度：主代理独立复跑——可见套件 5/5 PASS、隐藏套件失败在默认序列与 rng 1..50 上稳定、无崩溃无挂死、`reference` 41 项探针 0 失败。**注意**：主控复跑发现 run4 的隐藏 `condvar_broadcast_and_order` 实测**通过**（run_log 表格记为 FAIL；P036 由探针支持，结论不变），且 run1 的 `cond_signal_wakes_only_one` 探针失败但未编码，二者已记入该套件 `run_log.md`。

## 2. 一致性结果（裁决前）

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain / generation_mode / tests_passed / trigger_condition / test_escape_reason / repair_type / confidence | 1.000 | 1.000 | 6/6 |
| runtime_manifestation | 0.500 | 0.333 | 3/6 |
| technical_mechanism | 0.500 | 0.333 | 3/6 |
| generation_root_cause | 0.500 | 0.000 | 3/6 |
| detection_method | 0.333 | 0.000 | 2/6 |

## 3. 分歧结构分析

- **`technical_mechanism`（增补型）**：B 在 A 的 `lost_wakeup` / `state_machine_error` 之上再补另一个标签（3 条）。事实层无冲突——双方都认定 broadcast 是"唤醒没送到"、signal 是"等待者没等到锁就继续跑"。
- **`runtime_manifestation`（缩窄 + 替换）**：B 去掉 signal 案例的 `silent_error`（2 条缩窄），并在 P032 用 `hang` 换掉 `silent_error`（1 条替换）。
- **`generation_root_cause`（替换型）**：broadcast 三例，A = `missing_corner_case`、B = `misunderstood_spec`。**这是本轮唯一实质性的定义边界争议**：规则写明之后，"写了却被短路绕过"与"读错了规格"如何分。
- **`detection_method`（增补 + 替换）**：B 把"仅逐项探针报出"的条目读成 `runtime_invariant`。**这是跨套件复现的读法**——T2 的 v4-pro 辅助复标也独立做了同样的事，说明 v1.5 未写死该边界。

**kappa 退化**：`generation_root_cause`（A 单取值 `missing_corner_case`=3 例，另一取值 3 例）与 `detection_method`（A 单取值 `hidden_test`）在本批上预期一致率高、kappa 无信息量（v1.4 R7）。

## 4. 与 T1/T2/T3 对比

| 批次 | 机制层分歧的主导类型 | 本轮新暴露的边界 |
|---|---|---|
| T1（P001–P014） | 替换型：根因五值边界 | `misunderstood_spec` 过宽 |
| T2（P015–P024） | 替换型 + 增补型：`incorrect_ownership` 无定义、R3a/R3b 重叠 | `no_hidden_composition_test` 判据 |
| T3（P025–P030） | 替换型：规格写明 vs 留白 | 规则位置与"替代读法"的取证 |
| T4（本表） | 增补型为主 + 1 类替换型 | 唤醒"没送到"vs"送错了"；检测仪器归属 |

共同结论不变：**分歧几乎从不来自证据（B 在只看原始证据、无标签的情况下事实层描述与 A 一致），而来自 codebook 的定义边界**。T4 的额外收获是：同一类故障（条件变量唤醒）内部还能再分出两个机制标签，且必须在编码前写死，否则会被"两标签都成立"的合理直觉摊开。

## 5. 裁决

逐条见 [adjudication_worksheet_kernel.md](./adjudication_worksheet_kernel.md)。据此：**四类分歧全部维持 A**（broadcast = `lost_wakeup` + `missing_corner_case` + `hang`；signal = `state_machine_error` + `wrong_output;silent_error`；检测一律 `hidden_test`），并新增 codebook v1.6 规则 **R13–R16**。`cases.csv` 的 P031–P036 六行**不做修改**。

## 6. 裁决后状态

裁决后一致率与裁决前相同（A 未改动；B 的表按独立性记录保留、不追溯修改）：`runtime_manifestation` 0.500、`technical_mechanism` 0.500、`generation_root_cause` 0.500、`detection_method` 0.333。

**报告口径**：本批必须同时给出"裁决前一致率"与"裁决规则 + 分歧类型"，不能只报一致率——因为 B 的读法在 v1.5 下**可辩**（尤其 `runtime_invariant` 与 `misunderstood_spec` 两处），分歧本身是 v1.5 边界不足的证据，而不是 B 的编码错误。

## 7. 下一阶段建议

1. 冻结 **v1.6**，T5 及新增案例一律按 v1.6 编码；把 R13/R14/R15 回灌到 T1/T2 的争议条目（尤其 T2 的 `no_hidden_composition_test` 与 T4 的 detection 边界同源）。
2. 复核 T4 是否漏编 run1 的 signal 故障（见 run_log"主控独立复跑记录"），若确认则 T4 = 7 条。
3. 真人第二编码者按 v1.6 复核 P001–P036。
