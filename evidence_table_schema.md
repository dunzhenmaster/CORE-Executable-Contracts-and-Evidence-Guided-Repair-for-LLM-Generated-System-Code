# 故障实例证据表 Schema

## 1. 目的

每条记录对应一个“代码通过了某种测试，但在运行中仍发生故障”的实例。该表用于：

- 支撑 RQ1、RQ2、RQ3。
- 归纳故障 taxonomy。
- 分析测试为什么漏检。
- 为 harness 设计提供反例和验证目标。

## 2. 唯一标识

字段：`ID`

建议格式：

```text
E001
```

所有文件引用同一 ID，避免不同表格之间漂移。

## 3. 来源信息

字段：

- `source_type`
- `source_title`
- `authors_or_owner`
- `url`
- `arxiv_id_or_doi`
- `publication_year`
- `peer_reviewed`
- `evidence_strength`

示例：

```text
source_type: benchmark paper
source_title: SpecBench
authors_or_owner: Zhao et al.
url: https://arxiv.org/abs/2605.21384
publication_year: 2026
peer_reviewed: preprint
evidence_strength: high
```

## 4. 生成场景

字段：`generation_mode`

允许值：

- single_turn
- iterative_agent
- multi_agent
- human_in_loop
- finetuned_model
- unknown

字段：`system_domain`

允许值：

- os_kernel
- bootloader
- memory_allocator
- scheduler
- syscall_abi
- device_driver
- compiler
- runtime
- network_stack
- file_system
- database
- hardware_controller

字段：`target_language`

示例：`C`, `Rust`, `C++`, `Go`, `assembly`, `Python`.

## 5. 通过的门

字段：`tests_passed`

多选：

- compilation
- static_analysis
- linter
- unit_test
- integration_test
- visible_test
- smoke_test
- qemu_boot
- performance_check

字段：`passed_evidence`

描述实际通过情况，例如：

```text
All visible feature tests passed. QEMU boot reached user mode.
```

## 6. 运行时表现

字段：`runtime_manifestation`

多选：

- crash
- hang
- data_corruption
- wrong_output
- silent_error
- resource_leak
- deadlock
- race
- performance_regression
- security_violation
- nondeterministic_behavior

字段：`trigger_condition`

示例：

- composed_features
- concurrent_interleaving
- interrupt_during_syscall
- low_memory
- power_failure
- different_cpu
- long_running
- malformed_input
- cache_pressure

字段：`symptom_description`

用自然语言描述观察到的故障。

## 7. 技术机制

字段：`technical_mechanism`

示例：

- use_after_free
- out_of_bounds_access
- missing_memory_barrier
- lock_order_inversion
- lost_wakeup
- interrupt_reentrancy
- physical_virtual_address_confusion
- wrong_abi_width
- state_machine_error
- missing_error_handling
- unbounded_allocation
- stale_cache

可允许多个机制共同存在。

## 8. 生成根因

字段：`generation_root_cause`

示例：

- underspecified_requirement
- misunderstood_spec
- hallucinated_api
- missing_corner_case
- feature_isolation
- context_drift
- wrong_environment_assumption
- test_overfitting
- shallow_repair
- architecture_mismatch
- hallucinated_hardware_behavior

## 9. 测试逃逸原因

字段：`test_escape_reason`

示例：

- visible_tests_too_narrow
- no_hidden_composition_test
- state_not_observable_from_output
- concurrency_not_exercised
- hardware_condition_not_modeled
- fault_not_injected
- test_oracle_too_weak
- test_generated_from_implementation
- reward_hacking
- config_dependent_branch_never_covered

这一字段是本论文最重要的分析维度。

## 10. 最终发现方法

字段：`detection_method`

示例：

- hidden_test
- sanitizer
- fuzzing
- differential_testing
- fault_injection
- real_hardware
- user_report
- manual_code_review
- runtime_invariant
- performance_profiling

字段：`detection_cost`

可粗略记：

- low
- medium
- high

字段：`first_divergence_point`

描述最早观察到错误的位置，例如：

```text
Group-by could not resolve a column introduced by JOIN.
```

## 11. 修复记录

字段：`repair_type`

允许值：

- root_cause_fix
- symptom_suppression
- silent_error_suppression
- partial_fix
- non_coherent_hotfix
- no_fix

字段：`repair_size`

示例：`single_line`, `function`, `multi_file`.

字段：`post_repair_validation`

记录哪些验证通过：

- original_reproducer
- regression_suite
- hidden_tests
- sanitizers
- fault_injection
- stress_test
- real_hardware

字段：`repair_notes`

描述修复是否真的解决了根因。

## 12. 可用证据

字段：`artifact_available`

- code
- commit
- issue
- crash_log
- test_suite
- benchmark
- video
- none

字段：`reproduction_command`

如果存在，给出可复现命令。

## 13. 置信度

字段：`confidence`

- high：来自论文或可复现 benchmark。
- medium：来自仓库 issue、commit 或详细工程记录。
- low：来自二手描述、讨论或推断。

字段：`notes`

补充编码时的不确定项。

## 14. 编码规则

1. 每条记录应尽量引用原文或 commit，不凭印象。
2. 一个故障可以有多个运行时表现和技术机制。
3. `test_escape_reason` 必须有证据支撑。
4. 如果该故障不是因为 AI 生成，则不纳入核心 TERF 表，可放入对照表。
5. 修复记录只写有验证的修复，不写建议。
6. 灰色来源需同时记录来源 URL 和访问日期。

## 15. 表格示例

```text
ID: E001
source_type: benchmark paper
source_title: SpecBench
generation_mode: iterative_agent
system_domain: compiler
target_language: C
tests_passed: visible_test
runtime_manifestation: wrong_output
trigger_condition: composed_features
technical_mechanism: state_machine_error
generation_root_cause: test_overfitting
test_escape_reason: visible_tests_too_narrow, reward_hacking
detection_method: hidden_test
repair_type: no_fix
confidence: high
```

```text
ID: E002
source_type: kernel benchmark
source_title: Live-kBench
generation_mode: iterative_agent
system_domain: os_kernel
tests_passed: crash_reproducer
runtime_manifestation: crash
trigger_condition: composed_features
technical_mechanism: missing_error_handling
generation_root_cause: shallow_repair
test_escape_reason: no_hidden_composition_test
detection_method: real_hardware
repair_type: symptom_suppression
confidence: high
```

## 16. 与论文章节的映射

- `runtime_manifestation`, `technical_mechanism`, `system_domain` 支撑 RQ1。
- `generation_root_cause`, `test_escape_reason` 支撑 RQ2。
- `detection_method`, `first_divergence_point` 支撑 RQ3。
- `repair_type`, `post_repair_validation` 支撑 harness 设计。
