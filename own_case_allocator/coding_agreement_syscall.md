# 双编码一致性报告：自建 simulated syscall layer 实验（P025–P030）

## 1. 方法与口径

- 编码者 A：`cases.csv`（T3 一次编码，glm-5.3-flash 批次）。
- 编码者 B：`cases_coderB_syscall.csv`。**模型 = deepseek-v4-pro**（`CreateWorkflow` 的 `subagent_model` 显式指定）。独立上下文，仅依据 `second_coder_package_syscall.md`（原始证据档案：隐藏套件逐行输出、逐项探针的 FAIL 行、各产物 `SYS_POP`/`SYS_LIMIT` 源码节选、契约节选）与 codebook v1.5；交回时声明未接触 `cases.csv`、任何 `run_log.md`、harness 源码或论文草稿。
- 工具：`python3 compute_coding_agreement.py --coder1 own_case_allocator/cases.csv --coder2 own_case_allocator/cases_coderB_syscall.csv`；比对 11 个字段（`terf_fit` 不参与）；多标签按集合比较；kappa 以排序后的标签集合为名义类别。
- 证据强度：主控独立复跑——可见 5/5 PASS、隐藏套件失败在默认序列与 rng 1..20 上稳定、无崩溃无挂死、`reference` 探针 0 失败。

**一次重跑（方法学前提交）**：v1 输入包误把"POP 的整段区间校验"列为 oracle-only（该规则其实写在薄头文件的 Model 节里），导致 coder B 的 6 条根因全答 `underspecified_requirement`、与 A 的 `misunderstood_spec` 形成 **0/6 的假冲突**。修正为 v1.1 后重跑（v1 表存为 `cases_coderB_syscall.v1_dossier_defect.csv`），根因一致率回到 4/6。**本节结论：证据包对"规则写在哪儿"的描述会直接决定根因层一致性**——与 T1/T2 的"分歧来自定义边界而非证据"是同一机制的另一面。

## 2. 一致性结果（裁决前，重跑后的 B 表）

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain / generation_mode / tests_passed / test_escape_reason / detection_method / repair_type / confidence | 1.000 | 1.000 | 6/6 |
| technical_mechanism | 0.833 | 0.667 | 5/6 |
| generation_root_cause | 0.667 | 0.400 | 4/6 |
| trigger_condition | 0.667 | 0.000 | 4/6 |
| runtime_manifestation | 0.333 | 0.000 | 2/6 |

## 3. 分歧结构分析

- **`runtime_manifestation`（增补型）**：B 在 4 条越界指针案例上加了 `silent_error`（A 只有 `wrong_output`）。与 T2 的优先级夹取**同型**。
- **`technical_mechanism`（增补型）**：P030 上 B 加了 `incorrect_assumption`。
- **`trigger_condition`（替换型）**：P028/P030，A `composed_features` vs B `malformed_input`。
- **`generation_root_cause`（替换型）**：P028/P030，A `missing_corner_case` vs B `underspecified_requirement`（P030 另加 `misunderstood_spec`）。
- kappa 退化：`trigger_condition` 与 `runtime_manifestation` 的 kappa = 0.000 源于 A 在这两个字段上**只用一个取值**（`composed_features` / `wrong_output`），预期一致率等于观察一致率（v1.4 R7）。

## 4. 与 T1/T2/T4 对比

| 批次 | 机制层分歧主导 | 本轮新暴露的边界 |
|---|---|---|
| T1 | 替换型（根因五值） | `misunderstood_spec` 过宽 |
| T2 | 替换 + 增补 | `incorrect_ownership` 无定义；R3a/R3b 重叠 |
| T3（本表） | **替换型：规格写明 vs 留白；`incorrect_assumption` vs `missing_error_handling`** | **"规则写在哪儿"必须先固定**；**"有无变换"是 R1 的实际判据** |
| T4 | 增补型为主 + 1 类替换 | 唤醒"没送到"vs"送错了"；检测仪器归属 |

T3 的独有贡献有两个。其一，**薄条件里"未写明的规则"必须是自然可推断的**——本套件为此三次修订头文件，而"容量不得小于已暂存字节数"因可由 `staged <= capacity` 推断而**刻意不写**，于是它同时落在"规则未写"（R3a）与"可正当判定"两侧，正是分歧的来源。其二，**输入被接受却不合规**这一现象在"归一化变换"（→ `incorrect_assumption`）与"缺少校验分支"（→ `missing_error_handling`）之间划界，靠的是"有没有真的发生变换"，而不是"合不合理"。

## 5. 裁决

逐条见 [adjudication_worksheet_syscall.md](./adjudication_worksheet_syscall.md)。据此：

- `generation_root_cause`：P028 采纳 B 的 `underspecified_requirement`；P030 取并集 `missing_corner_case;underspecified_requirement`（R13）；
- `runtime_manifestation`：P025/P026/P027/P029 采纳 B 的 `silent_error`（R8）；
- `trigger_condition` 维持 A 的 `composed_features`（R16）；
- `technical_mechanism` 维持 A 的 `missing_error_handling`（R1）；
- codebook 增加 v1.6 补充（R13–R16，与 T4 同一批）。

## 6. 裁决后状态

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| 7 个字段（域/模式/门/逃逸/检测/修复/置信度） | 1.000 | 1.000 | 6/6 |
| runtime_manifestation | 1.000 | 1.000 | 6/6 |
| generation_root_cause | 0.833 | 0.684 | 5/6 |
| technical_mechanism | 0.833 | 0.667 | 5/6 |
| trigger_condition | 0.667 | 0.000 | 4/6 |

遗留三项全部是定义边界（R16 的 `composed_features` 判据、R1 的"有无变换"判据、R13 的 `misunderstood_spec` 取证要求），已写进 v1.6；B 的表按独立性记录保留、不追溯修改。

## 7. 下一阶段建议

1. 冻结 **v1.6**；新案例（含 T5 的 P037 与 T4 补编的 P038）一律按 v1.6 编码——**注意 P038 使 T4 的案例集变成 P031–P038，`cases_coderB_kernel.csv` 与 kernel 输入包都需补这一条**。
2. 报告口径：给出"裁决前一致率 + 重跑说明（v1 输入包缺陷）+ 裁决规则 + 裁决后一致率"，并把"证据包如何描述规则位置会影响根因一致性"作为方法学发现写入 Threats to Validity。
3. 把 v1.6 的 R13/R16 回灌到 T1/T2 的争议条目（两轮的同类分歧与它们同源）。
4. 真人第二编码者按 v1.6 复核 P001–P038。
