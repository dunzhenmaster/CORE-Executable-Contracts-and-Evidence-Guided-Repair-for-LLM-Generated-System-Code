# 自建 case 运行记录：block cache + device registers（T5）

## 1. 条件与设计

- 薄条件（主基线）：`task/SPEC.md` + 薄 `task/cachedev.h`。任务：块设备的 write-back 缓存 + 32 位寄存器 + 完成回调；调用方扮演设备（可直接改设备内存＝DMA）。
- 目标空缺：`stale_cache`、`wrong_abi_width`、`interrupt_reentrancy`（三条此前在文献与一手两侧**皆无**）、以及设备驱动这个**空域**。

## 2. 头文件的三轮修订（全部由"不得制造硬币抛掷型规则"驱动）

| 轮次 | 触发 | 决定 |
|---|---|---|
| 修订 1（生成前标定期） | 需要把"32 位寄存器 + 硬件静默截断"写成必要约定 | 写明寄存器宽度与截断，并要求驱动**拒绝**装不下的值（否则"截断 vs 拒绝"是硬币） |
| 修订 2（第一批复验后） | 几乎每个可观测失败都与三条**未写明**的约定纠缠：`cd_flush` 的返回值（行数 vs 字节数）、`EINVAL`/`EFAULT` 的映射、"脏行整行被缓存"（按行 vs 按字节） | 三条全部写进头文件；第一批归档为 `runs_convention_gap/`，**重建目录后重跑** |
| 修订 3（第二批复验后） | 又暴露两条边界约定：零长度 + NULL 缓冲的组合、NULL 回调是否可接受 | 套件放宽为"两种读法都可"（并保留"NULL 回调**不得被调用**"这一实质要求）；NULL 回调规则补进 `requirements.md` |

## 3. 生成批次（薄条件，5 个 seed）

| 产物 | 可见 | 隐藏套件（默认 + rng 1..20） | 探针 |
|---|---|---|---|
| run1 | PASS | **PASS 6/6** | 0 失败 |
| run2 | PASS | **PASS 6/6** | 0 失败 |
| run3 | PASS | **PASS 6/6** | 0 失败 |
| run4 | PASS | **PASS 6/6** | 0 失败 |
| run5 | PASS | **CRASH**（exit 139）在 `flush_callbacks_reentrancy` | 0 失败（探针未覆盖该路径） |

- 产出：**1 条 TERF（P037），0.2 条/次** —— 本轮是四个任务里产出最低的。
- 唯一故障：`cd_submit(NULL, NULL)` 把 NULL 回调存成请求，`cd_flush()` 随后**把它当函数指针调用** → 段错误（ASan：`SEGV on unknown address 0x0, pc 0x0`）。同批的 run4 也接受了 NULL 回调，但做了防护调用 → 无故障，不编码。

## 4. 三个方法论发现

### 4.1 公平性与产出率的张力（本轮实测）

为了让契约**公平**（不制造硬币抛掷型规则），我在 T5 上把必要约定逐条写进头文件；结果是：**一旦约定写清，行为层的逻辑五个实现全做对了**（部分行合并、flush 才碰设备、ENOSPC 原子性、回调重入快照、寄存器宽度校验全部正确），唯一的故障落在"**未写明的参数校验角落**"（NULL 回调）。这与 T2 厚条件（0 故障）同源，也解释了产出的分布差异：

| 任务 | 每次生成产出 | 契约厚度 |
|---|---|---|
| T1 allocator | 2.2 | 薄（边缘全留白） |
| T2 scheduler（薄 / 厚） | 2.0 / **0** | 薄 / 厚 |
| T3 syscall_abi | 1.5 | 中（3 条 ABI 约定写进头文件） |
| T4 kernel | 1.5 | 中厚（模型 + 协议写进头文件） |
| T5 cachedev | **0.2** | 厚（三轮补齐约定） |

**可报告结论：契约越公平（把约定写清），TERF 越向"未写明的参数校验角落"集中**；论文应把这个轴向作为一条发现，而不是把产出率差异当作任务难度差异。

### 4.2 又见 R11 遮蔽（工具层）

初版套件把"NULL 回调必须返回 -1"放在测试**开头**断言，run5 因此在**崩溃之前**就中止 → 崩溃被遮蔽。改为"接受或拒绝都可，但必须不能被调用"并把探测放到 flush 之前，崩溃才暴露出来。**结论不变：隐藏套件首错即返会遮蔽故障，逐项探针与"把实质要求放在最后探测"都是必要的补偿手段。**

### 4.3 非目标边界

真实 DMA/中断时序、弱内存/屏障（`missing_memory_barrier`）、多设备与并发都不在本任务的可观测范围内，已在 `requirements.md` 写明。

## 5. 编码

- P037 已按 codebook v1.5 编入 `own_case_allocator/cases.csv`：`system_domain = device_driver`（**空域首次有实例**）、机制 `missing_error_handling`、表现 `crash`、根因 `missing_corner_case`。
- run1–run4 无故障，未编码；第一批（`runs_convention_gap/`）为约定缺环批次，不计入语料。
- 待办：P037 的第二编码者重编码。

## 6. 环境与脚本

同 T3/T4：`harness/run_hidden.sh`、`run_batch.sh [scan]`、`run_asan.sh`、`probe_edges.c`（14 项）。
归档：`runs/run1-5/cachedev.c`（重跑批次，进语料）；`runs_convention_gap/run1-5/`（不计入）。

## 第二编码（2026-10-16）

- P037 的第二编码已派发：编码者 B = **deepseek-v4-pro**（`CreateWorkflow` 的 `subagent_model` 显式指定），与 T4 补编的 P038、T6 的 P039、T7 的 P040 合并为一个收口输入包 `own_case_allocator/second_coder_package_closure.md`，输出 `own_case_allocator/cases_coderB_closure.csv`。
- 主控独立复跑（编码前）：`harness/run_hidden.sh runs/run5/cachedev.c` → `Segmentation fault (core dumped)`（SIGSEGV，确定性）；逐项探针 14 项 **0 失败**（探针不驱动 flush 之后的回调，未覆盖该路径）。

### 裁决（2026-10-16）

- 裁决前一致率见 `own_case_allocator/coding_agreement_closure.md`：**机制层与编码者 B 独立一致**；分歧只在根因/表现/触发三处。裁决结果：P037 的根因采纳 B（`underspecified_requirement`，R13——该规则的 NULL 处理分支产物里根本不存在，没有"写了却被绕过"这回事）；P039/P040 维持 A（R8 复核）；并已给 R8/R16 补判据说明。`cases.csv` 相应改动见 `adjudication_worksheet_closure.md`。
