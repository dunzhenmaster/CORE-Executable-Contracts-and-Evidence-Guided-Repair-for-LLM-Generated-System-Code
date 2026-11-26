# 证据基线冻结（2026-10-17）

> **2026-11-24 状态更正：** 本文件冻结的是重建前的 50 条混合模型 P 语料（GLM 38 / DeepSeek Flash 9 / V4 Pro 3）。
> 该表已于 2026-11-24 被纯 DS-Flash 的 39 条语料替换，旧表归档为
> `own_case_allocator/cases_archive_mixed_models_20261124.csv`。当前 `cases.csv` 的规模、分层计数和哈希以
> `DSFLASH_REBUILD_20261124.md` 为准；本文件 §1–§5 的数字**不再对应当前 `cases.csv`**。
> 修复臂（§6）仍对应旧 allocator 产物，尚未在新语料上重跑。需要重新冻结时先确认修复臂口径，再运行
> `python3 freeze_evidence.py --write`。

论文正文只引用本文件的数字；任何数据变更后重跑 `python3 freeze_evidence.py --write`。

## 1. 文件与哈希

| 用途 | 路径 | md5 |
|---|---|---|
| first-hand corpus | `own_case_allocator/cases.csv` | `7ff0e7215b76e5d6a4ec44ea2fb86f9c` |
| repair arm | `own_case_allocator/repair_stage/repair_results.csv` | `9eab2aa467cf2ccf938be300f370f0d7` |
| literature corpus | `evidence_table_expanded.csv` | `f0eb6f9ba101c1603de0d1273b9e79da` |
| gap report | `corpus_gap_report.md` | `dd1a8df716dfd36136c591eb5f0cdc03` |
| codebook | `codebook_v1.1.md` | `fbbf5db85e4d6f50445cc880cec4ff6e` |
| coding agreement (closure) | `own_case_allocator/coding_agreement_closure.md` | `8fa708fad8c4c10471c347a70205c919` |

## 2. 规模

- 文献：筛查 79，`terf_fit=yes` **45**。
- 一手：**40**（baseline 39，core_repair 1）。
- 修复臂：**13** 条尝试（条件 `core_repair`，仅 allocator）。

## 3. 一手语料分层计数（multi-label，每标签计一次）

- `system_domain`：`memory_allocator`=14，`scheduler`=10，`os_kernel`=9，`syscall_abi`=6，`device_driver`=1
- `runtime_manifestation`：`wrong_output`=32，`silent_error`=12，`crash`=4，`data_corruption`=3，`hang`=3，`security_violation`=1
- `trigger_condition`：`composed_features`=22，`malformed_input`=18
- `technical_mechanism`：`incorrect_assumption`=18，`incorrect_ownership`=6，`missing_error_handling`=4，`state_machine_error`=4，`lost_wakeup`=3，`out_of_bounds_access`=3，`lock_order_inversion`=1，`missing_memory_barrier`=1，`use_after_free`=1
- `generation_root_cause`：`underspecified_requirement`=14，`missing_corner_case`=10，`feature_isolation`=8，`misunderstood_spec`=8，`shallow_repair`=1
- `test_escape_reason`：`visible_tests_too_narrow`=40，`no_hidden_composition_test`=3，`test_oracle_too_weak`=1
- `detection_method`：`hidden_test`=40，`sanitizer`=3
- `repair_type`：`no_fix`=39，`partial_fix`=1（artifact 基线状态；修复臂结果见 §6）

## 4. 文献语料分层计数（`terf_fit=yes`）

- `system_domain`：`runtime`=27，`compiler`=8，`database`=4，`os_kernel`=4，`device_driver`=1，`memory_allocator`=1
- `runtime_manifestation`：`wrong_output`=26，`silent_error`=11，`performance_regression`=8，`crash`=5，`data_corruption`=4，`resource_leak`=2，`unknown`=2，`hang`=1，`nondeterministic_behavior`=1，`security_violation`=1
- `trigger_condition`：`different_configuration`=19，`composed_features`=18，`malformed_input`=3，`unknown`=2，`different_cpu`=1，`long_running`=1，`low_memory`=1
- `technical_mechanism`：`incorrect_assumption`=29，`architecture_mismatch`=7，`unknown`=6，`incorrect_ownership`=2，`missing_error_handling`=1，`out_of_bounds_access`=1，`unbounded_allocation`=1
- `generation_root_cause`：`unknown`=13，`test_overfitting`=8，`feature_isolation`=5，`architecture_mismatch`=4，`misunderstood_spec`=4，`shallow_repair`=4，`wrong_environment_assumption`=4，`context_drift`=2，`underspecified_requirement`=2，`hallucinated_api`=1，`missing_corner_case`=1
- `test_escape_reason`：`visible_tests_too_narrow`=19，`no_hidden_composition_test`=9，`test_oracle_too_weak`=9，`state_not_observable_from_output`=7，`config_dependent_branch_never_covered`=5，`reward_hacking`=2，`fault_not_injected`=1，`hardware_condition_not_modeled`=1
- `detection_method`：`hidden_test`=18，`differential_testing`=12，`manual_code_review`=6，`performance_profiling`=4，`real_hardware`=3，`fuzzing`=2，`fault_injection`=1，`static_analysis`=1
- `repair_type`：`no_fix`=35，`root_cause_fix`=6，`partial_fix`=2，`silent_error_suppression`=1，`symptom_suppression`=1

## 5. 逐任务 case 数（一手）

- `allocator-v1`：13
- `cachedev-v1`：1
- `capability-v1`：1
- `kernel-v1`：7
- `scheduler-v1`：10
- `syscall-v1`：6
- `wmem-v1`：1

## 6. 修复臂

- `no_fix`：1
- `root_cause_fix`：12

## 8. 正文 → 数据源

| 论文位置 | 数据源 |
|---|---|
| 摘要、§1.4、§4.1 规模 | 本文件 §2 |
| §4.3–§4.6 分布表 | 本文件 §3（一手）、§4（文献）；对照版见 `corpus_gap_report.md` §2 |
| §4.7 跨层链条 | `cases.csv` 的 `coder_notes` / `first_divergence_point` |
| §6.1 任务套件与产出率 | 各任务 `run_log.md`；`corpus_gap_report.md` §4 |
| §6.2 逐任务案例 | `cases.csv`（P-id）；各任务 `run_log.md` |
| §6.4 双编码可靠性 | `coding_agreement_{P,S,syscall,kernel,closure}.md` |
| §6.5 修复子研究 | `repair_results.csv`；本文件 §6 |
| §10 threats（混杂） | `cases.csv` 的 `model_name` 列 |
