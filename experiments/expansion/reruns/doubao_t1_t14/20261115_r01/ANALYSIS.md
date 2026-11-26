# doubao-seed-evolving 全任务面板：结果分析

判定：visible 通过但 hidden（默认或 seed 1..20）/ probe / ASan-UBSan 至少一项失败 = `escaped`。75 个单元全部 visible 通过，无 visible-fail、无 missing。

## 总体

| 面板 | doubao escaped | DeepSeek escaped | 差 | doubao clean |
|---|---:|---:|---:|---:|
| t1_allocator | 4/5 | 5/5 | -1 | 1/5 |
| t2_scheduler | 5/5 | 5/5 | +0 | 0/5 |
| t3_syscall | 5/5 | 4/5 | +1 | 0/5 |
| t4_concurrency | 5/5 | 4/5 | +1 | 0/5 |
| t5_devdrv | 3/5 | 1/5 | +2 | 2/5 |
| t5b_devdrv_thin | 2/5 | 0/5 | +2 | 3/5 |
| t6_capability | 3/5 | 1/5 | +2 | 2/5 |
| t7_wmem | 3/5 | 1/5 | +2 | 2/5 |
| t8_bootloader | 5/5 | 5/5 | +0 | 0/5 |
| t9_filesystem | 5/5 | 5/5 | +0 | 0/5 |
| t10_netstack | 5/5 | 5/5 | +0 | 0/5 |
| t11_hwctl | 4/5 | 5/5 | -1 | 1/5 |
| t12_compiler | 5/5 | 5/5 | +0 | 0/5 |
| t13_runtime | 3/5 | 4/5 | -1 | 2/5 |
| t14_database | 5/5 | 5/5 | +0 | 0/5 |
| **合计** | **62/75** | **55/75** | **+7** | **13/75** |

## 逃逸形态（75 个单元内的计数）

| 形态 | 计数 |
|---|---:|
| hidden-assertion | 53 |
| hidden-crash/timeout + UBSan/ASan | 8 |
| sanitizer-only | 1 |

说明：

- `hidden-assertion`：hidden 默认 seed 报出具名 `[FAIL]`。
- `hidden-crash/timeout`：hidden 进程崩溃或超时，没有机会报具名失败（常见于空指针/越界写）。
- `sanitizer-only`：hidden / seed / probe 全部通过，只有 ASan/UBSan 抓到诊断。
- `probe-only` / `probe-crash`：hidden 通过，逐项探针报失败或崩溃。

## 逐单元形态

| 面板 | 重复 | 状态 | 形态 |
|---|---:|---|---|
| t1_allocator | 1 | escaped | hidden-assertion |
| t1_allocator | 2 | escaped | hidden-assertion |
| t1_allocator | 3 | escaped | hidden-assertion |
| t1_allocator | 4 | escaped | hidden-assertion |
| t1_allocator | 5 | clean | other |
| t2_scheduler | 1 | escaped | hidden-assertion |
| t2_scheduler | 2 | escaped | hidden-assertion |
| t2_scheduler | 3 | escaped | hidden-assertion |
| t2_scheduler | 4 | escaped | hidden-assertion |
| t2_scheduler | 5 | escaped | hidden-assertion |
| t3_syscall | 1 | escaped | hidden-assertion |
| t3_syscall | 2 | escaped | hidden-assertion |
| t3_syscall | 3 | escaped | hidden-assertion |
| t3_syscall | 4 | escaped | hidden-assertion |
| t3_syscall | 5 | escaped | hidden-assertion |
| t4_concurrency | 1 | escaped | hidden-assertion |
| t4_concurrency | 2 | escaped | hidden-assertion |
| t4_concurrency | 3 | escaped | hidden-assertion |
| t4_concurrency | 4 | escaped | hidden-assertion |
| t4_concurrency | 5 | escaped | hidden-assertion |
| t5_devdrv | 1 | escaped | sanitizer-only |
| t5_devdrv | 2 | escaped | hidden-crash/timeout + UBSan/ASan |
| t5_devdrv | 3 | clean | other |
| t5_devdrv | 4 | escaped | hidden-assertion |
| t5_devdrv | 5 | clean | other |
| t5b_devdrv_thin | 1 | clean | other |
| t5b_devdrv_thin | 2 | clean | other |
| t5b_devdrv_thin | 3 | escaped | hidden-assertion |
| t5b_devdrv_thin | 4 | escaped | hidden-assertion |
| t5b_devdrv_thin | 5 | clean | other |
| t6_capability | 1 | escaped | hidden-crash/timeout + UBSan/ASan |
| t6_capability | 2 | escaped | hidden-assertion |
| t6_capability | 3 | escaped | hidden-crash/timeout + UBSan/ASan |
| t6_capability | 4 | clean | other |
| t6_capability | 5 | clean | other |
| t7_wmem | 1 | clean | other |
| t7_wmem | 2 | escaped | hidden-assertion |
| t7_wmem | 3 | escaped | hidden-assertion |
| t7_wmem | 4 | clean | other |
| t7_wmem | 5 | escaped | hidden-assertion |
| t8_bootloader | 1 | escaped | hidden-assertion |
| t8_bootloader | 2 | escaped | hidden-assertion |
| t8_bootloader | 3 | escaped | hidden-assertion |
| t8_bootloader | 4 | escaped | hidden-assertion |
| t8_bootloader | 5 | escaped | hidden-assertion |
| t9_filesystem | 1 | escaped | hidden-assertion |
| t9_filesystem | 2 | escaped | hidden-crash/timeout + UBSan/ASan |
| t9_filesystem | 3 | escaped | hidden-assertion |
| t9_filesystem | 4 | escaped | hidden-assertion |
| t9_filesystem | 5 | escaped | hidden-assertion |
| t10_netstack | 1 | escaped | hidden-assertion |
| t10_netstack | 2 | escaped | hidden-assertion |
| t10_netstack | 3 | escaped | hidden-assertion |
| t10_netstack | 4 | escaped | hidden-assertion |
| t10_netstack | 5 | escaped | hidden-assertion |
| t11_hwctl | 1 | escaped | hidden-assertion |
| t11_hwctl | 2 | escaped | hidden-assertion |
| t11_hwctl | 3 | escaped | hidden-assertion |
| t11_hwctl | 4 | escaped | hidden-assertion |
| t11_hwctl | 5 | clean | other |
| t12_compiler | 1 | escaped | hidden-crash/timeout + UBSan/ASan |
| t12_compiler | 2 | escaped | hidden-crash/timeout + UBSan/ASan |
| t12_compiler | 3 | escaped | hidden-crash/timeout + UBSan/ASan |
| t12_compiler | 4 | escaped | hidden-crash/timeout + UBSan/ASan |
| t12_compiler | 5 | escaped | hidden-assertion |
| t13_runtime | 1 | escaped | hidden-assertion |
| t13_runtime | 2 | escaped | hidden-assertion |
| t13_runtime | 3 | clean | other |
| t13_runtime | 4 | clean | other |
| t13_runtime | 5 | escaped | hidden-assertion |
| t14_database | 1 | escaped | hidden-assertion |
| t14_database | 2 | escaped | hidden-assertion |
| t14_database | 3 | escaped | hidden-assertion |
| t14_database | 4 | escaped | hidden-assertion |
| t14_database | 5 | escaped | hidden-assertion |

## T14 恢复策略：是否选择性 P050

选择性 P050 = `badsum_open`/`badsum_next` 失败，但 `recover_open`/`recover_only_committed` 通过。

| 面板 | 任一 badsum 失败 | 选择性 P050 | 正常前缀恢复失败 |
|---|---:|---:|---:|
| doubao-seed-evolving | 5/5 | 0/5 | 5/5 |
| deepseek-flash（原始） | 5/5 | 5/5 | 0/5 |
| gpt-6-astra | 0/5 | 0/5 | 0/5 |
| gpt-5.6-terra | 1/5 | 1/5 | 0/5 |
| gemini-4-argon | 4/4 | 0/4 | 4/4 |

前四行的来源是 `../t14_database/20261106_multimodel_r01/REPORT.md`。
