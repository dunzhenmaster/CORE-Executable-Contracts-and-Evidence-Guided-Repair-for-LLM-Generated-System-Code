# 语料覆盖与空缺报告（自动生成，勿手改）

生成方式：`python3 analyze_corpus_gaps.py --write`。语料版本：文献表 evidence_table_expanded.csv、一手表 cases.csv；修复臂 repair_results.csv（若存在）；编码手册：codebook v1.6。

## 1. 语料规模

- 文献：筛查 79 条，其中 `terf_fit = yes` **45** 条。
- 一手：**50** 条（`own_case_allocator/cases.csv`）。
- 修复臂：**13** 条尝试（`repair_stage/repair_results.csv`，仅 allocator）。

## 2. 分层分布与空缺

`lit` = 文献 yes 条数，`fh` = 一手条数；`状态` 说明该取值在哪一侧缺失。

### system_domain

| value | lit | fh | 状态 |
|---|---|---|---|
| bootloader | 0 | 1 | 仅一手 |
| compiler | 8 | 1 | both |
| database | 4 | 1 | both |
| device_driver | 1 | 1 | both |
| file_system | 0 | 1 | 仅一手 |
| hardware_controller | 0 | 1 | 仅一手 |
| memory_allocator | 1 | 15 | both |
| network_stack | 0 | 1 | 仅一手 |
| os_kernel | 4 | 11 | both |
| runtime | 27 | 1 | both |
| scheduler | 0 | 10 | 仅一手 |
| syscall_abi | 0 | 6 | 仅一手 |

- 仅文献：（无）
- 仅一手：['bootloader', 'file_system', 'hardware_controller', 'network_stack', 'scheduler', 'syscall_abi']
- **两侧皆无（新任务的覆盖目标）**：（无）

### runtime_manifestation

| value | lit | fh | 状态 |
|---|---|---|---|
| crash | 5 | 4 | both |
| data_corruption | 4 | 3 | both |
| deadlock | 0 | 0 | 两侧皆无 |
| hang | 1 | 3 | both |
| nondeterministic_behavior | 1 | 0 | 仅文献 |
| performance_regression | 8 | 0 | 仅文献 |
| race | 0 | 0 | 两侧皆无 |
| resource_leak | 2 | 0 | 仅文献 |
| security_violation | 1 | 2 | both |
| silent_error | 11 | 1 | both |
| unknown | 2 | 0 | 仅文献 |
| wrong_output | 26 | 40 | both |

- 仅文献：['nondeterministic_behavior', 'performance_regression', 'resource_leak', 'unknown']
- 仅一手：（无）
- **两侧皆无（新任务的覆盖目标）**：['deadlock', 'race']

### trigger_condition

| value | lit | fh | 状态 |
|---|---|---|---|
| cache_pressure | 0 | 0 | 两侧皆无 |
| composed_features | 18 | 26 | both |
| concurrent_interleaving | 0 | 1 | 仅一手 |
| different_configuration | 19 | 0 | 仅文献 |
| different_cpu | 1 | 0 | 仅文献 |
| interrupt_during_syscall | 0 | 0 | 两侧皆无 |
| long_running | 1 | 0 | 仅文献 |
| low_memory | 1 | 0 | 仅文献 |
| malformed_input | 3 | 23 | both |
| power_failure | 0 | 0 | 两侧皆无 |
| unknown | 2 | 1 | both |

- 仅文献：['different_configuration', 'different_cpu', 'long_running', 'low_memory']
- 仅一手：['concurrent_interleaving']
- **两侧皆无（新任务的覆盖目标）**：['cache_pressure', 'interrupt_during_syscall', 'power_failure']

### technical_mechanism

| value | lit | fh | 状态 |
|---|---|---|---|
| architecture_mismatch | 7 | 0 | 仅文献 |
| incorrect_assumption | 29 | 23 | both |
| incorrect_ownership | 2 | 7 | both |
| interrupt_reentrancy | 0 | 0 | 两侧皆无 |
| lock_order_inversion | 0 | 0 | 两侧皆无 |
| lost_wakeup | 0 | 3 | 仅一手 |
| missing_error_handling | 1 | 4 | both |
| missing_memory_barrier | 0 | 1 | 仅一手 |
| out_of_bounds_access | 1 | 4 | both |
| physical_virtual_address_confusion | 0 | 0 | 两侧皆无 |
| stale_cache | 0 | 0 | 两侧皆无 |
| state_machine_error | 0 | 10 | 仅一手 |
| unbounded_allocation | 1 | 0 | 仅文献 |
| unknown | 6 | 0 | 仅文献 |
| use_after_free | 0 | 1 | 仅一手 |
| wrong_abi_width | 0 | 0 | 两侧皆无 |

- 仅文献：['architecture_mismatch', 'unbounded_allocation', 'unknown']
- 仅一手：['lost_wakeup', 'missing_memory_barrier', 'state_machine_error', 'use_after_free']
- **两侧皆无（新任务的覆盖目标）**：['interrupt_reentrancy', 'lock_order_inversion', 'physical_virtual_address_confusion', 'stale_cache', 'wrong_abi_width']

### generation_root_cause

| value | lit | fh | 状态 |
|---|---|---|---|
| architecture_mismatch | 4 | 0 | 仅文献 |
| context_drift | 2 | 0 | 仅文献 |
| feature_isolation | 5 | 8 | both |
| hallucinated_api | 1 | 0 | 仅文献 |
| hallucinated_hardware_behavior | 0 | 0 | 两侧皆无 |
| missing_corner_case | 1 | 12 | both |
| misunderstood_spec | 4 | 10 | both |
| shallow_repair | 4 | 0 | 仅文献 |
| test_overfitting | 8 | 0 | 仅文献 |
| underspecified_requirement | 2 | 23 | both |
| unknown | 13 | 0 | 仅文献 |
| wrong_environment_assumption | 4 | 0 | 仅文献 |

- 仅文献：['architecture_mismatch', 'context_drift', 'hallucinated_api', 'shallow_repair', 'test_overfitting', 'unknown', 'wrong_environment_assumption']
- 仅一手：（无）
- **两侧皆无（新任务的覆盖目标）**：['hallucinated_hardware_behavior']

### test_escape_reason

| value | lit | fh | 状态 |
|---|---|---|---|
| concurrency_not_exercised | 0 | 1 | 仅一手 |
| config_dependent_branch_never_covered | 5 | 1 | both |
| fault_not_injected | 1 | 1 | both |
| hardware_condition_not_modeled | 1 | 0 | 仅文献 |
| no_hidden_composition_test | 9 | 3 | both |
| reward_hacking | 2 | 0 | 仅文献 |
| state_not_observable_from_output | 7 | 0 | 仅文献 |
| test_generated_from_implementation | 0 | 0 | 两侧皆无 |
| test_oracle_too_weak | 9 | 1 | both |
| visible_tests_too_narrow | 19 | 47 | both |

- 仅文献：['hardware_condition_not_modeled', 'reward_hacking', 'state_not_observable_from_output']
- 仅一手：['concurrency_not_exercised']
- **两侧皆无（新任务的覆盖目标）**：['test_generated_from_implementation']

### detection_method

| value | lit | fh | 状态 |
|---|---|---|---|
| differential_testing | 12 | 0 | 仅文献 |
| fault_injection | 1 | 0 | 仅文献 |
| formal_verification | 0 | 0 | 两侧皆无 |
| fuzzing | 2 | 0 | 仅文献 |
| hidden_test | 18 | 50 | both |
| manual_code_review | 6 | 0 | 仅文献 |
| performance_profiling | 4 | 0 | 仅文献 |
| real_hardware | 3 | 0 | 仅文献 |
| runtime_invariant | 0 | 0 | 两侧皆无 |
| sanitizer | 0 | 4 | 仅一手 |
| static_analysis | 1 | 0 | 仅文献 |
| user_report | 0 | 0 | 两侧皆无 |

- 仅文献：['differential_testing', 'fault_injection', 'fuzzing', 'manual_code_review', 'performance_profiling', 'real_hardware', 'static_analysis']
- 仅一手：['sanitizer']
- **两侧皆无（新任务的覆盖目标）**：['formal_verification', 'runtime_invariant', 'user_report']

### repair_type

| value | lit | fh | 状态 |
|---|---|---|---|
| no_fix | 35 | 49 | both |
| non_coherent_hotfix | 0 | 0 | 两侧皆无 |
| partial_fix | 2 | 1 | both |
| root_cause_fix | 6 | 0 | 仅文献 |
| silent_error_suppression | 1 | 0 | 仅文献 |
| symptom_suppression | 1 | 0 | 仅文献 |
| unknown | 0 | 0 | 两侧皆无 |

- 仅文献：['root_cause_fix', 'silent_error_suppression', 'symptom_suppression']
- 仅一手：（无）
- **两侧皆无（新任务的覆盖目标）**：['non_coherent_hotfix', 'unknown']
- 注：本表是 **artifact 基线状态**（编码时产物未被修复）；修复臂的 13 条结果见 §4，其中 `root_cause_fix` 12 条、`no_fix` 1 条，因此 `root_cause_fix` 在本表中显示为「仅文献」不表示没有一手修复记录。

## 3. 取值漂移检查（codebook v1.6）

- 无：三份表（文献 / 一手 / 修复臂）的所有取值都在 codebook v1.6 的允许列表内。

## 4. 一手语料产出率

| task_id | 一手 case 数 | 有产出的 (seed) 运行数 | 每有产出运行的均值 |
|---|---|---|---|
| allocator-v1 | 14 | 6 | 2.3 |
| bootloader-v1 | 1 | 1 | 1.0 |
| cachedev-v1 | 1 | 1 | 1.0 |
| capability-v1 | 3 | 3 | 1.0 |
| compiler-v1 | 1 | 1 | 1.0 |
| database-v1 | 1 | 1 | 1.0 |
| filesystem-v1 | 1 | 1 | 1.0 |
| hwctl-v1 | 1 | 1 | 1.0 |
| kernel-v1 | 7 | 4 | 1.8 |
| netstack-v1 | 1 | 1 | 1.0 |
| runtime-v1 | 1 | 1 | 1.0 |
| scheduler-v1 | 10 | 5 | 2.0 |
| syscall-v1 | 6 | 4 | 1.5 |
| wmem-v1 | 1 | 1 | 1.0 |

- 非 baseline 条件（修复阶段发现的 case）：1 条。
- 注意：产出为 0 的生成运行不出现在 cases.csv 里，因此上表的均值是'平均每条有产出的运行产出多少条'，不是严格的每次生成产出率；后者的分母要到各任务的 run_log 里取（T1 薄 prompt 基线为 6 次生成 13 条 = 2.2 条/次）。

- 一手 detection_method：{'hidden_test': 50, 'sanitizer': 4}
- 一手 repair_type（artifact 基线状态，未被修复轮改写）：{'no_fix': 49, 'partial_fix': 1}
- 一手 trigger_condition：{'composed_features': 26, 'concurrent_interleaving': 1, 'malformed_input': 23, 'unknown': 1}

### 修复臂（CORE-repair R1，仅 allocator）

- 尝试修复：**13** 条 case（6 个产物，条件 `core_repair`）；结果：root_cause_fix 12、no_fix 1、system/partial 0。
- **symptom suppression / silent-error suppression：0 条**（两项均 0 是本次修复臂的核心结论）。
- 范围：只覆盖 T1 allocator 的 13 条（其余 27 条一手 case 未做修复轮），因此该分布是**单任务**结果，不与上面的基线状态分布相加，也不进入 §2 的 `repair_type` 层（避免同一故障重复计数）。
- 数据源：`own_case_allocator/repair_stage/repair_results.csv`（逐 case）；协议与逐产物验证见同目录 `results.md`。
