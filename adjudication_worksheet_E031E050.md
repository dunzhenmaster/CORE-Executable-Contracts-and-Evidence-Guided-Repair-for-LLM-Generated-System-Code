# E031–E050 裁决工作表

用途：第二编码（`evidence_table_expanded_coderB_v1.1_E031E050.csv`）与主表（`evidence_table_expanded.csv`）之间的分歧，需读全文后逐条裁决。

口径：编码者 A 为主表标注；编码者 B 为基于 arXiv 摘要的独立重编码。分歧不自动判定 A 错，需据全文定。

统一规则（codebook v1.3）：`terf_fit = no` 的行没有 TERF 实例，故障刻画字段一律记 `unknown`，相关现象写入 `coder_notes`。

## 工作表

| ID | 来源 | terf_fit | 争议字段 | 建议处置 | 裁决 |
|---|---|---|---|---|---|
| E031 | The Correctness Illusion in LLM-Generated GPU Kernels | yes | 无分歧 | 直接采用 A 表 | |
| E032 | VibeTensor | yes | repair_type | 全文确认是否报告了修复；有则 root_cause_fix，无则 unknown | |
| E033 | Automated Testing and Repair for Verified Compilers | uncertain | trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason, detection_method, repair_type | 全文确认是否存在"通过门后失败"实例；若仅为测试/修复方法，降为 no 并按 v1.3 清空故障字段 | |
| E034 | OSFoundry | no | trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason, detection_method, repair_type | 按 v1.3 清空故障字段，保留 coder_notes | |
| E035 | Beyond Crash-to-Patch | no | technical_mechanism, test_escape_reason, repair_type | 按 v1.3 处置；保留 shallow_repair 与 crash 的相关证据描述 | |
| E036 | AutoPatch | no | runtime_manifestation, trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason, detection_method | 按 v1.3 清空故障字段 | |
| E037 | MKEvolve | no | trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason, detection_method, repair_type | 按 v1.3 清空故障字段 | |
| E038 | Specula | no | tests_passed, runtime_manifestation, trigger_condition, technical_mechanism, generation_root_cause, repair_type | 按 v1.3 处置；目标代码非 AI 生成，detection_method 保留 formal_verification | |
| E039 | Strained Coherence | no | trigger_condition, technical_mechanism, generation_root_cause | 按 v1.3 清空；保留 reward_hacking 作为检测信号描述 | |
| E040 | hacktrace | no | trigger_condition, technical_mechanism, generation_root_cause | 按 v1.3 清空；detection_method 保留 runtime_invariant | |
| E041 | SpecGuard | no | tests_passed, trigger_condition, technical_mechanism, generation_root_cause, repair_type | 按 v1.3 清空故障字段 | |
| E042 | GenOS | no | tests_passed, trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason, detection_method, repair_type | 按 v1.3 清空；理论论文，detection_method 建议 unknown | |
| E043 | SaltBench | no | trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason | 按 v1.3 清空；保留 hidden_test 描述 | |
| E044 | Kernel Forge | no | trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason, repair_type | 按 v1.3 清空故障字段 | |
| E045 | Harness Engineering for LLM-Driven GPU Kernel Generation | no | trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason, repair_type | 按 v1.3 清空故障字段 | |
| E046 | Agentic Verification of Software Systems | no | trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason, repair_type | 按 v1.3 清空；detection_method 保留 formal_verification | |
| E047 | KEX-bench | no | technical_mechanism, generation_root_cause | 按 v1.3 清空；确认是否只有 exploit 生成失败，而非 TERF | |
| E048 | EvilGenie | no | trigger_condition, technical_mechanism, generation_root_cause | 按 v1.3 清空；保留 reward_hacking | |
| E049 | RGym | no | trigger_condition, technical_mechanism, generation_root_cause, test_escape_reason, repair_type | 按 v1.3 清空；目标 bug 非 AI 生成 | |
| E050 | AIRA | uncertain | technical_mechanism, generation_root_cause | 确认 fail-soft 是否为观测到的运行时失败；若仅为静态审计，字段记 unknown | |

## 使用方式

1. 逐条读全文，填最后一列。建议取值：`keep_A`、`take_B`、`merge`、`recode`。
2. 对 `terf_fit = no` 的行统一按 v1.3 处置，可批量裁决。
3. 裁决完成后，更新主表并重跑 `compute_coding_agreement.py`，把结果追加到 `coding_agreement_report.md` 第 9 节。
