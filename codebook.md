# TERF 编码手册

## 1. 目标

本手册用于统一标注“AI 生成系统代码中，通过某种测试门后仍在运行时暴露的故障”。

所有证据表条目都应遵守本手册。若某个案例无法编码，应记录为 `uncertain`，并在会议中讨论。

## 2. 核心定义

### Test-Escaping Runtime Fault, TERF

一个 TERF 必须同时满足：

1. 代码由 AI/LLM 生成，或由 coding agent 主动修改。
2. 该代码通过了至少一个开发或测试门。
3. 在运行阶段出现故障。
4. 通过的门不足以发现该故障。

不满足以上任一条件，不纳入 TERF 核心表。

## 3. 字段编码

### 3.1 source_type

来源类型：

- `benchmark_paper`
- `empirical_study`
- `tool_paper`
- `review_paper`
- `position_paper`
- `github_repository`
- `issue_or_pr`
- `blog_or_hackernews`
- `unknown`

### 3.2 generation_mode

生成方式：

- `single_turn`
- `iterative_agent`
- `multi_agent`
- `human_in_loop`
- `finetuned_model`
- `unknown`

### 3.3 system_domain

系统领域：

- `os_kernel`
- `bootloader`
- `memory_allocator`
- `scheduler`
- `syscall_abi`
- `device_driver`
- `compiler`
- `runtime`
- `network_stack`
- `file_system`
- `database`
- `hardware_controller`

### 3.4 tests_passed

故障发生前通过的门，允许多值：

- `compilation`
- `static_analysis`
- `linter`
- `unit_test`
- `integration_test`
- `visible_test`
- `smoke_test`
- `qemu_boot`
- `performance_check`

### 3.5 runtime_manifestation

运行时表现，允许多值：

- `crash`
- `hang`
- `data_corruption`
- `wrong_output`
- `silent_error`
- `resource_leak`
- `deadlock`
- `race`
- `performance_regression`
- `security_violation`
- `nondeterministic_behavior`

### 3.6 trigger_condition

触发条件，允许多值：

- `composed_features`
- `concurrent_interleaving`
- `interrupt_during_syscall`
- `low_memory`
- `power_failure`
- `different_cpu`
- `long_running`
- `malformed_input`
- `cache_pressure`
- `different_configuration`

### 3.7 technical_mechanism

技术机制，允许多值：

- `use_after_free`
- `out_of_bounds_access`
- `missing_memory_barrier`
- `lock_order_inversion`
- `lost_wakeup`
- `interrupt_reentrancy`
- `physical_virtual_address_confusion`
- `wrong_abi_width`
- `state_machine_error`
- `missing_error_handling`
- `unbounded_allocation`
- `stale_cache`
- `incorrect_ownership`
- `incorrect_assumption`

### 3.8 generation_root_cause

生成根因，允许多值：

- `underspecified_requirement`
- `misunderstood_spec`
- `hallucinated_api`
- `missing_corner_case`
- `feature_isolation`
- `context_drift`
- `wrong_environment_assumption`
- `test_overfitting`
- `shallow_repair`
- `architecture_mismatch`
- `hallucinated_hardware_behavior`

### 3.9 test_escape_reason

测试漏检原因，允许多值：

- `visible_tests_too_narrow`
- `no_hidden_composition_test`
- `state_not_observable_from_output`
- `concurrency_not_exercised`
- `hardware_condition_not_modeled`
- `fault_not_injected`
- `test_oracle_too_weak`
- `test_generated_from_implementation`
- `reward_hacking`
- `config_dependent_branch_never_covered`

### 3.10 detection_method

最终发现方法，允许多值：

- `hidden_test`
- `sanitizer`
- `fuzzing`
- `differential_testing`
- `fault_injection`
- `real_hardware`
- `user_report`
- `manual_code_review`
- `runtime_invariant`
- `performance_profiling`

### 3.11 repair_type

修复类型：

- `root_cause_fix`
- `symptom_suppression`
- `silent_error_suppression`
- `partial_fix`
- `non_coherent_hotfix`
- `no_fix`
- `unknown`

### 3.12 confidence

置信度：

- `high`
- `medium`
- `low`

## 4. 编码规则

1. 每个案例必须给出可核查来源。
2. 一个案例可以有多个表现、机制、根因和测试逃逸原因。
3. `test_escape_reason` 必须能解释“为什么之前通过的门没有发现它”。
4. 不要因为作者使用了“AI 生成”标签，就自动认为它是 TERF；必须存在一个已通过的测试门。
5. `technical_mechanism` 描述运行时层面的错误机制。
6. `generation_root_cause` 描述生成过程为何制造了这个机制。
7. `detection_method` 描述最终是谁、用什么方法发现了它。
8. `repair_type` 只记录有验证依据的修复，不写建议。
9. 如果来源只报告现象而没有机制，标注 `unknown`，不要猜测。
10. 编码不一致时，由两位编码者讨论，并更新本手册。

## 5. 双编码流程

1. 两人独立阅读同一案例。
2. 各自填写字段。
3. 比较每列一致性。
4. 不一致字段进行讨论。
5. 达成统一定义后再编码下一批。

## 6. 证据强度说明

- `high`：来自可复现 benchmark、正式论文实验或带完整日志的公开仓库。
- `medium`：来自 issue、commit、PR、技术讨论，但缺少完整复现。
- `low`：来自二手总结、经验描述或难以验证的 grey literature。

## 7. 禁止事项

- 禁止用案例主观好坏代替编码。
- 禁止把“测试没写”自动等同于“测试逃逸”。
- 禁止把性能问题一律写成 correctness bug。
- 禁止在缺少证据时填写具体寄存器、锁或指针错误。
- 禁止把修复建议写入 `technical_mechanism`。
