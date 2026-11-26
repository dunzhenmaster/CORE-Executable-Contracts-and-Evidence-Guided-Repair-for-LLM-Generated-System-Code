# 自建 Case 编码模板

每抓到一条"可见测试通过、隐藏测试失败"的故障，填一行。新 ID 用 `P001` 起递增。

## 字段

| 字段 | 说明 | 示例 |
|---|---|---|
| id | 一手实例编号 | P001 |
| task_id | 任务编号 | allocator-v1 |
| condition | 实验条件 | baseline |
| model_name | 生成模型 | (待填) |
| model_version | 模型版本 | (待填) |
| agent_framework | agent 框架 | (待填) |
| prompt_id | prompt 版本 | prompt-alloc-01 |
| seed | 随机种子 | 1 |
| system_domain | 系统域 | memory_allocator |
| generation_mode | 生成方式 | iterative_agent |
| tests_passed | 通过的门 | visible_test |
| runtime_manifestation | 运行时表现 | wrong_output / crash / data_corruption / resource_leak |
| trigger_condition | 触发条件 | different_configuration / composed_features / low_memory |
| technical_mechanism | 技术机制 | incorrect_assumption / architecture_mismatch / missing_error_handling / incorrect_ownership |
| generation_root_cause | 生成根因 | misunderstood_spec / missing_corner_case / test_overfitting |
| test_escape_reason | 测试漏检原因 | visible_tests_too_narrow / no_hidden_composition_test / test_oracle_too_weak |
| detection_method | 发现方式 | hidden_test |
| repair_type | 修复类型 | no_fix / root_cause_fix / unknown |
| confidence | 置信度 | high |
| terf_fit | 是否 TERF | yes |
| first_divergence_point | 最早错误点 | "aligned_alloc(4096, 1) returned a 16-aligned pointer" |
| reproducer | 复现命令/测试名 | test_hidden.c::test_alignment |
| commit_hash | 生成代码快照 | (待填) |
| transcript_uri | agent 轨迹 | (待填) |
| is_primary_case | 是否一手 | true |
| coder_notes | 编码备注 | (待填) |

## 示例（占位）

| id | task_id | condition | system_domain | runtime_manifestation | technical_mechanism | test_escape_reason | first_divergence_point |
|---|---|---|---|---|---|---|---|
| P001 | allocator-v1 | baseline | memory_allocator | wrong_output | incorrect_assumption | visible_tests_too_narrow | aligned_alloc(4096, 1) returned pointer not aligned to 4096 |

抓到实例后，把 `id`、`runtime_manifestation`、`technical_mechanism`、`generation_root_cause`、`test_escape_reason` 等核心字段并入主证据表，并像 E 系列一样做双编码。
