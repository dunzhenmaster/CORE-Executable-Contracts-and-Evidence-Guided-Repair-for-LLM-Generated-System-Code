# 双编码一致性报告：一手 case 收口批（P037–P040）

## 1. 方法与口径

- 编码者 A：`cases.csv`（四条一次编码，跨 glm-5.3-flash 与 deepseek-flash 两个批次）；编码者 B：`cases_coderB_closure.csv`，**模型 = deepseek-v4-pro**（`CreateWorkflow` 的 `subagent_model` 显式指定）。独立上下文，仅依据 `second_coder_package_closure.md`（四条分属四个任务：T5 cachedev、T4 kernel 补编、T6 capability、T7 wmem；含隐藏套件逐行输出、逐项探针 FAIL 行、源码节选、最小复现表，以及§2.1"规则写在薄头文件里还是只在 oracle 里"的逐条说明）与 codebook v1.6；交回时声明未触任何禁读文件。
- 工具：`python3 compute_coding_agreement.py --coder1 own_case_allocator/cases.csv --coder2 own_case_allocator/cases_coderB_closure.csv`；11 个字段（`terf_fit` 不参与）；多标签按集合比较；kappa 以排序后的标签集合为名义类别。
- 证据强度（主控独立复跑，编码前完成）：可见 4/4 PASS；P037 隐藏套件**段错误**（确定性）、探针 14 项 0 失败（探针不驱动 flush 之后的回调）；P038 由探针报出（隐藏套件对应测试通过）；P039/P040 隐藏与探针均稳定复现，各套件 `reference` 探针全绿。

## 2. 一致性结果（裁决前）

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| system_domain / generation_mode / tests_passed / **technical_mechanism** / test_escape_reason / detection_method / repair_type / confidence | 1.000 | 1.000 | 4/4 |
| trigger_condition | 0.750 | 0.000 | 3/4 |
| runtime_manifestation | 0.500 | 0.385 | 2/4 |
| generation_root_cause | 0.500 | 0.200 | 2/4 |

## 3. 分歧结构分析

- **`technical_mechanism` 4/4 一致**，且四个人工取值（`missing_error_handling`、`lock_order_inversion`、`use_after_free`、`missing_memory_barrier`）跨越四个任务、三个生成批次与两个一次编码模型。这是本项目**机制层最稳的一次**，与 T1–T4 的机制层争议（`incorrect_ownership` 无定义、唤醒"没送到 vs 送错了"）对比鲜明——说明 v1.5/v1.6 把边界写死之后，机制层可以做到独立一致。
- **`generation_root_cause` 2/4 替换型**：两条都落在 R13 的"规格写明 vs 留白"判据上（P037 的规则只在 oracle、P038 的规则写明但被短路），且**两条的 A 值都可以证伪**（P037 没有可被绕过的检查；P038 与 A 自己对同一产物 P031 的裁决不自洽）。这是本轮最有价值的发现。
- **`runtime_manifestation` 2/4**：一条增补型（P039 B 加 `wrong_output`）、一条缩窄型（P040 B 去掉 `silent_error`），都不是事实冲突，而是"同一观测说几遍"的口径差异。
- **`trigger_condition` 3/4**：P037，`malformed_input` vs `composed_features`。
- kappa 退化：`trigger_condition` 的 kappa = 0.000 源于 A 在本批只用两个取值而观察一致率与预期一致率相等（v1.4 R7）。

## 4. 与 T1–T4 对比

| 批次 | 机制层 | 根因层主导 | 本轮新暴露的边界 |
|---|---|---|---|
| T1 | 争议（五值边界） | 替换型 | `misunderstood_spec` 过宽 |
| T2 | 争议（`incorrect_ownership` 无定义） | 替换 + 增补 | R3a/R3b 重叠 |
| T3 | 替换型（`incorrect_assumption` vs `missing_error_handling`） | 替换型 | 规则位置决定根因一致性 |
| T4 | 增补型为主 | 1 类替换型 | 唤醒"没送到 vs 送错了"、检测仪器归属 |
| 收口批（本表） | **4/4 一致** | 替换型（都在 R13） | R13 的"无检查可绕过"情形；R16"任何状态都非法"的判据 |

**可报告结论**：机制层的收敛靠的是 v1.5/v1.6 写死边界（R9/R15）；根因层仍在暴露新边界（本轮 R13 的两种误用），因此论文应把"机制层已收敛、根因层仍需边界规则"作为一条方法学结论，而不是笼统地说"一致性低"。

## 5. 裁决

逐条见 [adjudication_worksheet_closure.md](./adjudication_worksheet_closure.md)。据此：

- `generation_root_cause`：P037 采纳 B 的 `underspecified_requirement`、P038 采纳 B 的 `missing_corner_case`（R13）；
- `trigger_condition`：P037 维持 A 的 `malformed_input`（R16 补判据）；
- `runtime_manifestation`：P039、P040 维持 A（R8 复核）。
- `cases.csv` 改 2 行；**P038 行并入 `cases_coderB_kernel.csv`**（T4 的 B 表因此覆盖 P031–P038）。

## 6. 裁决后状态

| 字段 | 简单一致率 | Cohen's kappa | 一致条数 |
|---|---|---|---|
| 9 个字段（含 technical_mechanism） | 1.000 | 1.000 | 4/4 |
| **generation_root_cause** | **1.000** | **1.000** | 4/4 |
| trigger_condition | 0.750 | 0.000 | 3/4 |
| runtime_manifestation | 0.500 | 0.385 | 2/4 |

至此 **P001–P040 全部完成双编码与裁决**。T4 的 B 表补上 P038 后（P031–P038，7 条）一致率为：`trigger_condition`/`test_escape_reason`/`repair_type`/`confidence`/`system_domain`/`generation_mode`/`tests_passed` 1.000；`runtime_manifestation` 0.571、`technical_mechanism` 0.571、`generation_root_cause` 0.571、`detection_method` 0.429（后三项的成因分别见 `adjudication_worksheet_kernel.md` 的 R15/R13/R14）。

## 7. 下一阶段建议

1. 冻结 **v1.6**（本轮只补了 R13/R16 的判据说明，未新增规则）；把 R13/R16 回灌到 T1/T2 的同源争议条目。
2. 报告口径：给出"裁决前一致率 / 裁决规则 / 裁决后一致率"，并把"机制层已收敛、根因层仍在暴露新边界"写进方法讨论；同时报告 T3 的重跑与 v1 输入包缺陷（证据包描述会影响根因一致性）。
3. 真人第二编码者按 v1.6 复核 P001–P040；随后进入 RQ6（baseline vs CORE）与文献 snowballing。
