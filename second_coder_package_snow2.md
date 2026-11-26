# 第二编码者输入包（第二轮）：E070–E079

## 0. 任务

对 10 条记录（E070–E079）做**独立编码**。只依据本包的全文摘录、来源信息与 `codebook_v1.1.md`（v1.6，R1–R16）。**不要读取** `evidence_table_expanded.csv`、`cases.csv` 或任何现有编码；不要上网搜索。

输出：`/root/vibe coding生成os类代码 运行时错误 诊断与修复/evidence_table_coderB_snow2.csv`，表头：

```
id,source_title,source_type,system_domain,generation_mode,tests_passed,runtime_manifestation,trigger_condition,technical_mechanism,generation_root_cause,test_escape_reason,detection_method,repair_type,confidence,terf_fit,coder_notes
```

10 行，id 从 E070 到 E079。多标签用 `;`。

**允许值必须从下面这张表里选**（上一轮有编码者自造了 `gpu_kernel` 等非法值；这次请逐字段核对）：

- `system_domain`：os_kernel, bootloader, memory_allocator, scheduler, syscall_abi, device_driver, compiler, runtime, network_stack, file_system, database, hardware_controller
- `source_type`：benchmark_paper, tool_paper, kernel_benchmark, empirical_study, review_paper, github_repository
- `generation_mode`：single_turn, iterative_agent, multi_agent, human_in_loop, finetuned_model, unknown
- `tests_passed`：compilation, static_analysis, linter, unit_test, integration_test, visible_test, smoke_test, qemu_boot, performance_check, crash_reproducer
- `runtime_manifestation`：crash, hang, data_corruption, wrong_output, silent_error, resource_leak, deadlock, race, performance_regression, security_violation, nondeterministic_behavior, unknown
- `trigger_condition`：composed_features, concurrent_interleaving, interrupt_during_syscall, low_memory, power_failure, different_cpu, long_running, malformed_input, cache_pressure, different_configuration
- `technical_mechanism`：use_after_free, out_of_bounds_access, missing_memory_barrier, lock_order_inversion, lost_wakeup, interrupt_reentrancy, physical_virtual_address_confusion, wrong_abi_width, state_machine_error, missing_error_handling, unbounded_allocation, stale_cache, incorrect_ownership, incorrect_assumption, architecture_mismatch, unknown
- `generation_root_cause`：underspecified_requirement, misunderstood_spec, hallucinated_api, missing_corner_case, feature_isolation, context_drift, wrong_environment_assumption, test_overfitting, shallow_repair, architecture_mismatch, hallucinated_hardware_behavior, unknown
- `test_escape_reason`：visible_tests_too_narrow, no_hidden_composition_test, state_not_observable_from_output, concurrency_not_exercised, hardware_condition_not_modeled, fault_not_injected, test_oracle_too_weak, test_generated_from_implementation, reward_hacking, config_dependent_branch_never_covered, unknown
- `detection_method`：hidden_test, sanitizer, fuzzing, differential_testing, fault_injection, real_hardware, user_report, manual_code_review, runtime_invariant, performance_profiling, formal_verification, static_analysis, unknown
- `repair_type`：root_cause_fix, symptom_suppression, silent_error_suppression, partial_fix, non_coherent_hotfix, no_fix, unknown
- `confidence`：high, medium, low
- `terf_fit`：yes, no

判据：TERF 四条件（AI 生成/修改；通过至少一个开发门；运行期失败；该门没有观察/触发失败条件）。文献的 `generation_root_cause` **只在该来源自己陈述了生成原因时填写**，只由失败现象反推的一律 `unknown`（本轮新增规则，见 codebook 讨论中的 R17）。摘录不支持的字段用 `unknown` 并在 `coder_notes` 写明。

## 1. 来源与摘录

### E070–E071 | Contract-Grade Verifier（arXiv:2608.12700）
- 12 项对抗性契约检查器，审计 2,638 个"已被公共系统自己的 harness 判为正确"的机器生成 GPU kernel。
- 各 gate 计数：EXC-01 non-finite 868（34.2%）；CMP-01 varied input 608；CMP-03 new shape 420；PRC-02 full-precision accumulator 352；**ORD-01 reduction-order tolerance 351（13.7%）**；PRC-01 precision regimes 287；**EXC-02 subnormal handling 238（9.3%）**；ORD-03 adversarial reduction 136；ORD-02 nondeterministic 126；RES-01 device residency 45。
- “62.1% carry at least one contract violation and 39.5% fail a tolerance-free gate.”
E070 = EXC-02（subnormal）/ E071 = ORD-01（reduction order）。

### E072 | KernelBenchX（arXiv:2605.04956）
- “Correctness does not imply efficiency”: **46.6% of correct kernels are slower than the PyTorch eager baseline**; cross-hardware speedup variance reaches 21.4×.
- “compile success, semantic correctness, and useful acceleration are distinct outcomes that do not imply one another.”

### E073 | KernelGenBench（arXiv:2607.27231）
- “vLLM posed the strongest correctness challenge, cuBLAS set the highest performance ceiling.”
- “Success in a familiar source-hardware setting is not a reliable proxy for deployment readiness.”
- 同一 110 算子子集、统一 Triton 目标；AutoKernel 87%（NVIDIA）→25%（Iluvatar）。

### E074 | PeepholeBench（arXiv:2607.02684）
- “A patch may pass the tests by overfitting to the reported missed optimization cases (under-generalization), or by **generalizing beyond the test cases in ways that are semantically invalid or unprofitable**.”

### E075–E077 | LLM4LLM（arXiv:2608.21836）
- “We identify a benchmark-to-deployment gap: candidate kernels that appear correct and fast in standalone harnesses can exhibit different performance, safety, or phase behavior after integration into a real inference workload.”
- “The gap appears as **speedup reversal, deployment-time runtime failure, and phase-specific behavior** that is absent from isolated qualification.”
- “A latent out-of-bounds access can pass isolated qualification under a fresh allocator state yet fail after integration into the full model runtime.”
- “Standalone tensors are often allocated with adjacent mapped memory, so an out-of-bounds read can return a value without faulting.”
E075 = latent OOB；E076 = speedup reversal；E077 = phase-specific behavior。

### E078 | HealBench（arXiv:2609.39086）
- “AI-generated healing code … passes the target test in 28.68%.”
- “Among executions that pass, **HealGuard flags 17.4% whose healing-changed state may reach a protected operation**.”
- “On 684 controlled cases … In 342 of them, a value changed by healing reaches the protected operation, which is unsafe.”
- “Healing can therefore remove the immediate failure while leaving runtime state that later code uses incorrectly.”

### E079 | Code That Works, Environments That Don't（arXiv:2610.00425）
- “Coding agents … produce dependency specifications that are **inconsistent, redundant, or incomplete in ways that functional tests do not detect**.”
- “Passing tests confirm the prompt was sufficiently specified, ensuring that any dependency misspecification in the output is attributable to the agent.”
- 50 tasks / 4 languages；依赖声明一致性最低 7%。

## 2. 输出

写 `evidence_table_coderB_snow2.csv`（10 行 + 表头），每条 `coder_notes` 一句话引证据或计数。完成后只报告：路径、行数、判为 `no` 的条目（如有）及理由。
