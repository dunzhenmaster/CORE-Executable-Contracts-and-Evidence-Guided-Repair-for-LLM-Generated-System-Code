# 原始 DeepSeek 基线的逐面板逃逸口径（对照用）

来源：各 `own_case_*/run_log.md` 的生成批次表；只取"可见通过但 hidden 失败"的产物计数。T9 指当前 T9b 套件（含 `fs_rename`）。

| 面板 | 原始产物逃逸 | 一手 case | 依据 |
|---|---:|---|---|
| t1_allocator | 5/5 | P003–P013（11 条） | `own_case_allocator/run_log.md` Run 3–7 |
| t2_scheduler | 5/5 | P015–P024（10 条） | `own_case_scheduler/run_log.md` 批次 2 |
| t3_syscall | 4/5 | P025–P030（6 条） | `own_case_syscall/run_log.md` §3（run5 干净） |
| t4_concurrency | 4/5 | P031–P036（6 条） | `own_case_concurrency/run_log.md` §3（run5 干净） |
| t5_devdrv | 1/5 | P037（1 条） | `own_case_devdrv/run_log.md` §3 |
| t5b_devdrv_thin | 0/5 | 无 | `own_case_devdrv_thin/run_log.md`（薄契约对照） |
| t6_capability | 1/5 | P039（1 条） | `own_case_capability/run_log.md` §3 |
| t7_wmem | 1/5 | P040（1 条） | `own_case_wmem/run_log.md` §3 |
| t8_bootloader | 5/5 | P044（1 条） | `own_case_bootloader/run_log.md` §4 |
| t9_filesystem | 5/5 | P045（1 条） | `own_case_filesystem/run_log.md`（T9b；原 T9 无 rename 时 0/5） |
| t10_netstack | 5/5 | P046（1 条） | `own_case_netstack/run_log.md` §2 |
| t11_hwctl | 5/5 | P047（1 条） | `own_case_hwctl/run_log.md` §2 |
| t12_compiler | 5/5 | P048（1 条） | `own_case_compiler/run_log.md` §2 |
| t13_runtime | 4/5 | P049（1 条） | `own_case_runtime/run_log.md` §2（run5 干净） |
| t14_database | 5/5 | P050（1 条） | `own_case_database/run_log.md` §2 |
| **合计** | **55/75** | | |

注：case 条数不是产物数——一个产物可贡献多条 case（如 T1 Run 4 贡献 3 条）。本表的 `escaped` 定义为**产物级**：可见测试通过且 hidden 至少一项失败。
