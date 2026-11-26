# P 语料 DS-Flash 重建记录（2026-11-24）

## 0. 一句话

`own_case_allocator/cases.csv` 已替换为 **39 条、全部 `deepseek-flash`** 的一手语料；旧 50 条混合模型表归档为
`own_case_allocator/cases_archive_mixed_models_20261124.csv`。重建不是把旧 ID 原地改模型名，而是用归档的
DS-Flash 薄基线产物重新跑闸门、按实际缺陷重新编码。

## 1. 为什么不能原地改标

旧表 50 条 = GLM 38 + DeepSeek Flash 9 + DeepSeek V4 Pro 3。用 DS-Flash 归档批次逐条复跑后：

- 旧的非 DS 记录 41 条（P001–P038、P041–P043）中，约 **31 条**能在 DS 产物里找到同类缺陷；
- **9 条找不到**：P004、P008、P010、P011、P013、P024、P037、P042、P043；
- P022 只复现了 priority clamp，NULL 函数分支不复现；
- P014（aligned_alloc(16,0)）的缺陷在 DS 产物里 5/5 存在，但已并入“size-zero 被接受”的案例，不再单列；
- P038 的顺序缺陷在 DS 产物里与 broadcast 丢唤醒同源，已并入 broadcast 案例。

关键不可复现项：

| 旧记录 | 任务 | 为什么不能改标 |
|---|---|---|
| P037 | devdrv | 5/5 DS 产物都存了 NULL 回调但 `cd_flush` 有守卫，专用探针也不崩；GLM 的 P037 才崩。它是唯一的 `device_driver` 案例。 |
| P042 / P043 | capability | 10 个 DS capability 产物（RQ6 5 + 原 P039 批 5）里 0 复现；DS 只产出 P039 那条。 |
| P004 / P008 | allocator | DS 产物对 `realloc(p,0)` 和 `realloc(NULL,64)` 的行为是正确的。 |
| P010 / P011 / P013 | allocator | DS 产物的 free/coalesce 路径没有出现对应崩溃或合并失败。 |
| P024 | scheduler | DS 产物 `sched_run(10)` 在空系统上返回 0，不是 10。 |

## 2. 重建用的 DS-Flash 队列

全部是项目里已归档的、薄 prompt、全新上下文的 baseline 产物；本次只复跑闸门，不新生成。

| 任务 | 产物来源 | run 数 | 可见 | 隐藏失败 | 探针失败 | 新表案例 |
|---|---|---|---:|---:|---:|---:|
| T1 allocator | `experiments/expansion/flash_stage3_frozen/allocator/baseline` | 5 | 5/5 | 5/5 | —（T1 无 probe） | 8 |
| T2 scheduler | `experiments/expansion/flash_stage3_frozen/scheduler/baseline` | 5 | 5/5 | 5/5 | 5/5 | 10 |
| T3 syscall | `rq6/runs/baseline/syscall` | 5 | 5/5 | 5/5 | 5/5 | 6 |
| T4 kernel | `rq6/runs/baseline/kernel` | 5 | 5/5 | 4/5（run2 干净） | 2/5 | 6 |
| T5 devdrv | `experiments/expansion/flash_stage3_frozen/devdrv/baseline` | 5 | 5/5 | 0/5 | 0/5 | 0 |
| T6 capability | RQ6 5 + `own_case_capability/runs` 5 | 10 | 10/10 | 1/10 | 1/10 | 1 |
| T7 wmem | 原 DS 批次 | 5 | 5/5 | 1/5 | — | 1 |
| T8–T14 | 原 DS 批次（P044–P050） | 各 5 | — | 各 1 条 | — | 7 |

T5 是**负面结果**：5 个 DS 产物全部通过隐藏套件、探针和 ASan/UBSan。旧 P037 的 NULL-callback 缺陷在 DS 上不复现，所以新语料没有 `device_driver` 案例。

## 3. 新表构成（39 条）

| task_id | 案例数 | 缺陷类别 |
|---|---:|---|
| allocator-v1 | 8 | size-zero 被接受（4 产物 + run3）；invalid alignment；carve 块大小少算 HDR；realloc grow 少算 HDR |
| scheduler-v1 | 10 | priority clamp（5）；slot 不复用（3）；`sched_current` 0-based；`sched_sleep` 早醒一 tick |
| syscall-v1 | 6 | POP 只校验实际拷贝字节（1）；SYS_LIMIT 低于 staged（5） |
| kernel-v1 | 6 | condvar 等待者未拿到锁就返回（4）；broadcast 只唤醒一个（2） |
| capability-v1 | 1 | blob destroy 后跨任务句柄失效不彻底（原 P039） |
| wmem-v1 | 1 | 缺内存屏障（原 P040） |
| bootloader-v1 | 1 | 错误码映射（原 P044） |
| filesystem-v1 | 1 | rename 打开文件语义（原 P045） |
| netstack-v1 | 1 | 分片重组状态（原 P046） |
| hwctl-v1 | 1 | 寄存器宽度（原 P047） |
| compiler-v1 | 1 | 标签表容量错误码（原 P048） |
| runtime-v1 | 1 | ld/st 越界错误码（原 P049） |
| database-v1 | 1 | log 首条损坏判定（原 P050） |

- 模型：39/39 `model_name = deepseek-flash`，`model_version` 为空。
- 条件：39/39 `baseline`。
- 域：11 个（`memory_allocator`、`scheduler`、`os_kernel`、`syscall_abi`、`bootloader`、`file_system`、`network_stack`、`hardware_controller`、`compiler`、`runtime`、`database`）。
- **没有 `device_driver`**。

## 4. 旧 → 新 ID 对照

新表重新连续编号为 P001–P039，旧 ID 不能直接复用。类别级对照：

| 旧 ID | 新 ID | 说明 |
|---|---|---|
| P002/P003/P006/P009/P014（malloc0 / aligned0） | P001/P002/P003/P007/P008 | DS 产物 4 条 size-zero + run3 的 size-zero |
| P001/P007/P012（invalid alignment） | P004 | DS run3 |
| P005（carve overlap） | P005 | DS run3 的 aligned_lifecycle 损坏 |
| P004/P008/P010/P011/P013 | 无 | 不复现，未进入新表 |
| P015/P017/P019/P022（priority clamp） | P009/P010/P012/P013/P016 | DS 5 个产物 |
| P016/P018/P020/P021/P023（slot reuse） | P011/P014/P017 | DS 3 个产物 |
| —（新类别） | P015/P018 | `sched_current` off-by-one；`sched_sleep` 早醒 |
| P025/P026/P027/P029（POP range） | P019 | DS run1 |
| P028/P030（SYS_LIMIT） | P020–P024 | DS 5 个产物 |
| P032/P034/P035（condvar wait） | P025/P026/P028/P029 | DS 4 个产物 |
| P031/P033/P036/P038（broadcast） | P027/P030 | DS 2 个产物；顺序缺陷并入 |
| P024（run_empty） | 无 | 不复现 |
| P037（devdrv NULL callback） | 无 | 不复现，域丢失 |
| P039（capability destroy） | P031 | 原 DS 案例保留 |
| P040（wmem barrier） | P032 | 原 DS 案例保留 |
| P044–P050 | P033–P039 | 原 DS 案例保留 |

## 5. 对论文的直接影响

1. **规模**：P 从 50 → 39；baseline 39（旧表还有 1 条 core_repair P014，新表没有）。
2. **任务套件**：有案例的套件从 14 → 13（devdrv 为 0 产）。
3. **域覆盖**：从 12/12 → **11/12**，缺 `device_driver`。论文里“12/12 domains”必须改。
4. **模型表**：`Model | mixed | glm-5.3-flash … deepseek-flash …` 整行删除或改成单一 `deepseek-flash`。
5. **分布表/图**：所有按 `cases.csv` 字段统计的 P 侧数字都要用新表重算（`python3 freeze_evidence.py --write` 可重算，但先看第 6 节）。
6. **可靠性小节**：`cases_ai_coded.csv`、`cases_human_coded.csv`、`coding_agreement_*`、`adjudication_worksheet_*` 都按旧 P ID 组织，对新表不再成立；它们是旧语料的历史记录，不能直接引用到新表。
7. **修复臂**：`repair_stage/repair_results.csv` 的 13 条修复对应旧 allocator 产物，新表没有这些产物；修复子研究要么保留为“旧语料上的独立实验”，要么在 DS 产物上重跑。

## 6. 模型版本说明（4 还是 4.1）

新表和旧 DS 案例用的都是裸 **`deepseek-flash`**（官方 DeepSeek provider 的模型别名，和 `deepseek-v4-pro` 同一 provider）。项目记录里：

- `model_version` 50/50 旧行、39/39 新行都是空；
- 所有 DS 批次、MANIFEST、PREREG 只写 `deepseek-flash` 或 `deepseek/deepseek-flash$max`；
- 全项目没有一处把 P 语料标成 `v4` 或 `v4.1`；
- 本机另有 `new-provider-2/deepseek-v4.1-flash`（火山引擎 plan），P 语料从未引用它。

因此论文只能写 `deepseek-flash`，并注明“具体小版本未记录”。如果要写 4.1，需要把会话模型切到 pinned 的 `deepseek/deepseek-v4.1-flash` 或 `new-provider-2/deepseek-v4.1-flash` 重新生成一批，并全表记录该 ID；当前 39 条不能追认成 4.1。

## 7. 归档与可追溯

- 旧混合模型表：`own_case_allocator/cases_archive_mixed_models_20261124.csv`（50 行）
- 新表：`own_case_allocator/cases.csv`（39 行，md5 `b9b283a33cc7d66f22b5ebbaf709b090`）
- 新表构建脚本：`/root/pflash_audit_20261124/build_new_corpus.py`
- 闸门原始结果：`/root/pflash_audit_20261124/gate_summary.json`
- 复跑脚本：`/root/pflash_audit_20261124/run_gates.py`
- 专用探针（size-zero、devdrv NULL、scheduler edges）：`/root/pflash_audit_20261124/probes/`

旧表没有删除；新表是“覆盖”后的 canonical 版本。任何需要旧 P ID 的下游文件都应视为历史版本，不能和新表混用。
