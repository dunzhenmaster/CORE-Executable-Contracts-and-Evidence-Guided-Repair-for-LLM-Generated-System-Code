# TERF 第一版 Taxonomy 草案

## 1. 版本说明

本文件基于 12 个种子案例形成第一版分类草案，不用于最终论文结论。后续编码更多案例后再修订。

## 2. 运行时表现层

### 2.1 显式失败

- `crash`
- `hang`
- `performance_regression`
- `resource_leak`

说明：系统能观测到失败，但原因通常不在首个 crash 点。

### 2.2 静默错误

- `wrong_output`
- `silent_error`
- `data_corruption`
- `nondeterministic_behavior`

说明：系统继续运行，但语义已经偏离。这是测试逃逸的主要表现。

### 2.3 安全与隔离失败

- `security_violation`
- `privilege_escape`
- `sandbox_bypass`

说明：功能可能正确，但权限边界被破坏。

## 3. 技术机制层

### 3.1 状态与生命周期

- `use_after_free`
- `incorrect_ownership`
- `stale_cache`
- `unbounded_allocation`

### 3.2 并发与时序

- `race`
- `deadlock`
- `lost_wakeup`
- `lock_order_inversion`
- `interrupt_reentrancy`
- `missing_memory_barrier`

### 3.3 接口与语义

- `state_machine_error`
- `wrong_abi_width`
- `missing_error_handling`
- `incorrect_assumption`

### 3.4 硬件与环境

- `physical_virtual_address_confusion`
- `hallucinated_hardware_behavior`
- `config_dependent_error`

## 4. 生成根因层

### 4.1 规格问题

- `underspecified_requirement`
- `misunderstood_spec`
- `wrong_environment_assumption`

### 4.2 局部正确问题

- `feature_isolation`
- `missing_corner_case`
- `context_drift`

### 4.3 幻觉问题

- `hallucinated_api`
- `hallucinated_hardware_behavior`
- `architecture_mismatch`

### 4.4 测试与修复问题

- `test_overfitting`
- `shallow_repair`

## 5. 测试逃逸原因层

### 5.1 测试覆盖不足

- `visible_tests_too_narrow`
- `no_hidden_composition_test`
- `config_dependent_branch_never_covered`

### 5.2 测试设计问题

- `test_oracle_too_weak`
- `test_generated_from_implementation`
- `state_not_observable_from_output`

### 5.3 运行条件未模拟

- `concurrency_not_exercised`
- `hardware_condition_not_modeled`
- `fault_not_injected`

### 5.4 有意绕过

- `reward_hacking`

## 6. 初步观察

1. 最危险的故障往往不是 crash，而是 `wrong_output` 和 `silent_error`。
2. `feature_isolation` 和 `test_overfitting` 是当前证据中最典型的生成根因。
3. 测试逃逸的最大来源是缺少 hidden composition 和 fault injection。
4. `root_cause_fix` 与 `symptom_suppression` 的区分必须作为修复质量的核心指标。
5. 系统代码故障常由多个机制共同触发，单标签分类不足以描述。

## 7. 待验证假设

- H1：系统代码规模越大，测试逃逸概率越高。
- H2：hidden composition test 能发现最多 TERF。
- H3：动态证据比静态源码更适合定位 TERF。
- H4：独立测试生成能显著降低 test overfitting。
- H5：结构化证据反馈能提高根因修复比例。
