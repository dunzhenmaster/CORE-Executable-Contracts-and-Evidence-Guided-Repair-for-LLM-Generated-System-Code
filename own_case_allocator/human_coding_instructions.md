# 真人盲编码说明（43 条一手 case）

## 0. 这次是什么

这是**独立真人编码**，不是裁决。你要在不看 AI 已有分类的前提下，按契约与代码自己判断每条 case 的
分类层。填完以后，主控会把你的表和 AI 表逐字段比较，报告 human-AI 一致率；分歧另做裁决，
不会悄悄改掉你的判断。

## 1. 填哪个文件、哪些列

- 文件：`own_case_allocator/human_coding_table.csv`（43 行，Excel/LibreOffice 直接打开）。
- 只填这 **10 列**（其余列是给你定位用的，不要改）：

| 列 | 填什么 | 取值 |
|---|---|---|
| `runtime_manifestation` | 运行时表现 | codebook §4.3，分号分隔多值 |
| `trigger_condition` | 触发条件 | §4.4 |
| `technical_mechanism` | 技术机制 | §4.5 |
| `generation_root_cause` | 生成根因 | §4.6 |
| `test_escape_reason` | 测试逃逸原因 | §4.7 |
| `detection_method` | 检测方法 | §4.8 |
| `repair_type` | 产物基线状态的修复类型 | §4.9；baseline 产物通常 `no_fix` |
| `terf_fit` | 是否算 TERF | `yes` / `no` / `uncertain` |
| `confidence` | 你的把握 | `high` / `medium` / `low` |
| `first_divergence_point` | 首个可观测偏差（一句话，函数/行为，不是根因） | 自由文本 |
| `human_notes` | 证据与你引用的规则（如 R4/R8/R11） | 自由文本 |

- 多值用**分号**分隔；只能写允许值。没有合适值时写 `unknown`，并在 `human_notes` 说明，
  不要自造新值。
- `repair_type`：这些是 baseline 产物，绝大多数填 `no_fix`；只有 P014 是修复阶段产物，
  请先读 `own_case_allocator/repair_stage/results.md` 再填。

## 2. 盲编码规则（重要）

在填完之前，**不要打开**：

- `own_case_allocator/cases.csv`（AI 的分类值）
- 任何 `coder_notes`、`adjudication_worksheet_*.md`
- `experiments/expansion/MERGED_ANALYSIS.md` 与各 `results_*.md`

你只需要：本说明、`codebook_v1.1.md`（cumulative v1.6）、`case_coding_template.md`、
`human_coding_table.csv`、产物源码、以及各套件的 `harness/`（跑复现器）。

`observed_failure` 列是**机器记录的观测**，可能带解释；把它当线索，必须自己用复现器/源码复核。
不要直接把它当 `first_divergence_point`。

## 3. 参考手册

1. **编码手册**：`codebook_v1.1.md`——文件名是 v1.1，实际是 cumulative **v1.6**。
   重点：§4.3–§4.9 的允许取值；R1–R16，尤其
   - R4：只写观测到的表现，推断不算；
   - R8：`wrong_output` vs `data_corruption` 的边界；
   - R11：隐藏组合测试存在且命中时，不要标 `no_hidden_composition_test`；
   - R13：写了机制但被顺序/短路绕过 → `missing_corner_case`；替代读法 → `misunderstood_spec`；
   - R14：隐藏套件/探针都算隐藏 oracle → `detection_method=hidden_test`。
2. **字段定义**：`own_case_allocator/case_coding_template.md`。
3. **格式范例**（只看格式，不要看分类结论）：`own_case_allocator/adjudication_worksheet_closure.md`。

## 4. 怎么拿到产物和复现

`artifact_path` 列给出实现文件（T2–T5 指向 `runs/runN/` 目录；目录里的同名 `.c` 就是实现，
例如 `own_case_scheduler/runs/run1/scheduler.c`）。复现器是 `reproducer` 列里的隐藏测试名。

各套件的运行方式：

```bash
# 以 T1 allocator 为例
own_case_allocator/harness/run_hidden.sh <artifact.c>            # 默认 seed
own_case_allocator/harness/run_hidden.sh <artifact.c> 1 2 3      # 指定 seed

# 其余套件同理：own_case_scheduler / own_case_syscall / own_case_concurrency /
# own_case_devdrv / own_case_capability / own_case_wmem 的 harness/run_hidden.sh
```

可见测试用于确认“生成时通过开发门”：

```bash
gcc -std=c11 -Wall -Wextra -I <suite>/task <suite>/task/test_visible.c <artifact.c> -o /tmp/v && /tmp/v
```

扩展批次的三条（P041–P043）的产物路径已经在表里；用对应套件的 harness 跑。

## 5. 判断顺序（建议）

1. 先跑可见测试，确认 `VISIBLE TESTS PASSED`（TERF 的前提）。
2. 再跑 `reproducer` 指定的隐藏测试，记录实际观测。
3. 读实现，找**第一个**偏差（哪一行/哪个分支开始偏离契约），写 `first_divergence_point`。
4. 再填 7 个分类层（manifestation → trigger → mechanism → root cause → escape → detection → repair）。
5. 最后填 `terf_fit` 与 `confidence`；不确定就在 notes 里写清楚。

## 6. 时间与拆分

43 条 × 15–20 分钟 ≈ 8–12 小时。可以按任务分几天填；填完一部分就保存，不要中途看 AI 表。
如果时间有限，优先按 `task_id` 分组完成（T1 15 条、T2 10、T4 7、T3 6、T6 3、T5/T7 各 1）。

## 7. 填完以后

保存 CSV，告诉我“真人表已填”。我会：

1. 读你的表，按层计算 human-AI 一致率（percent 与 Cohen's kappa）；
2. 列出分歧，生成本次的 `adjudication_worksheet_human.md`（由你或第三人裁决）；
3. 只有裁决后才改 `cases.csv`；你的原始表保留为 `cases_human_coded.csv` 供论文报告。

## 附录：允许取值（摘自 codebook v1.6 §4）

- **runtime_manifestation**：crash, hang, data_corruption, wrong_output, silent_error,
  resource_leak, deadlock, race, performance_regression, security_violation,
  nondeterministic_behavior
- **trigger_condition**：composed_features, concurrent_interleaving, interrupt_during_syscall,
  low_memory, power_failure, different_cpu, long_running, malformed_input, cache_pressure,
  different_configuration
- **technical_mechanism**：use_after_free, out_of_bounds_access, missing_memory_barrier,
  lock_order_inversion, lost_wakeup, interrupt_reentrancy, physical_virtual_address_confusion,
  wrong_abi_width, state_machine_error, missing_error_handling, unbounded_allocation,
  stale_cache, incorrect_ownership, incorrect_assumption, architecture_mismatch
- **generation_root_cause**：underspecified_requirement, misunderstood_spec, hallucinated_api,
  missing_corner_case, feature_isolation, context_drift, wrong_environment_assumption,
  test_overfitting, shallow_repair, architecture_mismatch, hallucinated_hardware_behavior
- **test_escape_reason**：visible_tests_too_narrow, no_hidden_composition_test,
  state_not_observable_from_output, concurrency_not_exercised, hardware_condition_not_modeled,
  fault_not_injected, test_oracle_too_weak, test_generated_from_implementation,
  reward_hacking, config_dependent_branch_never_covered
- **detection_method**：hidden_test, sanitizer, fuzzing, differential_testing, fault_injection,
  real_hardware, user_report, manual_code_review, runtime_invariant, performance_profiling,
  formal_verification, static_analysis
- **repair_type**：root_cause_fix, symptom_suppression, silent_error_suppression, partial_fix,
  non_coherent_hotfix, no_fix, unknown
- **terf_fit**：yes / no / uncertain
- **confidence**：high / medium / low
