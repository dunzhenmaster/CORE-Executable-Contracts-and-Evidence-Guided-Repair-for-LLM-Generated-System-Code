# 裁决工作表（第二轮）：E070–E079

| ID | 采纳 B 的字段 | 维持 A 的字段（B 分歧不采纳） | 理由摘要 |
|---|---|---|---|
| E070 | — | domain=runtime；mechanism=incorrect_assumption；trigger=different_configuration；detection=differential_testing；repair=no_fix | subnormal 是合法输入；机制由"假设正常范围"支撑；12-gate 检查器是差分 |
| E071 | — | manifestation=wrong_output；mechanism=incorrect_assumption；trigger=different_configuration；escape=test_oracle_too_weak；detection=differential_testing | reduction order 是确定性的值错，非并发；容差是 oracle 弱 |
| E072 | — | domain=runtime；trigger=different_configuration；generation_mode=iterative_agent | 46.6% 慢于 eager 是同硬件结论，非 CPU 变化 |
| E073 | detection=real_hardware | domain=runtime；manifestation=wrong_output；root_cause=wrong_environment_assumption；escape=config_dependent_branch_never_covered；trigger=different_configuration | 跨平台在真实加速器上跑；算子源是配置分支 |
| E074 | manifestation=wrong_output;performance_regression | root_cause=misunderstood_spec；trigger=different_configuration；confidence=medium | "semantically invalid or unprofitable"；把规则换成更宽的规则（R13） |
| E075 | manifestation=data_corruption;crash；escape=no_hidden_composition_test;state_not_observable_from_output；trigger=composed_features | detection=differential_testing；repair=no_fix | latent OOB 可能读到值或 fault；需要完整运行时集成 |
| E076 | — | manifest=performance_regression；escape=test_oracle_too_weak；detection=performance_profiling | 隔离延迟是弱 oracle |
| E077 | mechanism=unknown；escape=config_dependent_branch_never_covered | manifestation=wrong_output；detection=differential_testing | "phase-specific" 不构成机制证据；按 serving phase 分支 |
| E078 | escape=state_not_observable_from_output | manifestation=security_violation；mechanism=incorrect_ownership；detection=static_analysis | 目标测试看不到状态安全；taint 分析属静态 |
| E079 | — | manifestation=crash；root_cause=wrong_environment_assumption；escape=config_dependent_branch_never_covered；detection=differential_testing | 依赖缺失导致执行失败；三层依赖对比是差分 |

**统一裁决**：`system_domain` 全部保留 `runtime`（GPU/加速器 kernel 的语料惯例；B 的 `hardware_controller` 是合法值但不符合惯例）；`generation_mode` 保留 `iterative_agent`（来源描述了 agentic 流程）；`repair_type` 保留 `no_fix`（未修复；v1.7 候选口径）。
