# doubao-seed-evolving 全任务套件复跑报告（`20261115_r01`）

## 结论

用火山引擎 plan 的 `new-provider-2/doubao-seed-evolving$enabled`，把项目里 **15 个生成面板 × 5 个独立重复 = 75 个单元**全部重跑了一遍（T1–T14 + T5 薄契约对照）。结果：

- **75/75 产出源码、75/75 独立编译并通过可见测试**（生成工作流的确定性检查，`units/` 与 `verification/` 各有日志）。
- **62/75 逃逸（82.7%）、13/75 干净**。逃逸的定义：可见测试通过，但 hidden（默认或 1..20 seed）/ 逐项 probe / ASan-UBSan 至少一项失败。
- 同一批任务套件上，原始 DeepSeek 基线是 **55/75**（73.3%）。整体差 +7，描述性 Fisher 精确检验 p = 0.237（探索性、未校正）；**差异集中在 T5–T7 这类“低产出率”任务**：doubao 11/20 vs DeepSeek 3/20（p = 0.019，探索性）。在 T8–T14 这类“几乎所有模型都会失败”的任务上两者相当（32/35 vs 34/35，p = 0.61）。
- 跨模型稳定性最高的是已有机制：T6 的 P039（身份在槽位复用后复活，doubao 1/5 复现）、T7 的 P040（release 只留在本核，doubao 3/3 逃逸产物复现）、T13 的 P049（trap 路径元数据少计，doubao 1/3 同型 + 2/3 halt-pc 相邻形态）、T8 的错误码映射与 T10 的错误路径生命周期。doubao 也带来新的形态：T2 的 `sched_run` 停止规则、T3 的 `SYS_LIMIT` 收缩、T4 的 condvar「signal 后不等锁释放」、T12 的 `as_error` 空指针崩溃、T5 的 UBSan 越界（hidden/probe 都漏、只有 sanitizer 抓到）。
- 仪器层面：**hidden 默认 seed 单独捕获 61/62 个逃逸**；ASan/UBSan 额外抓到 1 个（T5 run1）；逐项 probe 与 1..20 seed 扫描没有增加任何 artifact 级唯一检出（与 `experiments/exp_a` 的结论一致）。
- T14 的恢复策略：doubao **5/5 逃逸，但不是 DeepSeek 的选择性 P050**——5/5 连「正常已提交前缀 + 未提交尾部」都打不开（`recover_open`/`recover_only_committed` 失败），性质更接近 Gemini-4 Argon 面板。

## 1. 范围、模型与隔离

| 项 | 值 |
|---|---|
| 批次 | `experiments/expansion/reruns/doubao_t1_t14/20261115_r01/` |
| 模型 | `new-provider-2/doubao-seed-evolving`，推理档 `enabled` |
| 面板 | T1–T14 全部 14 个任务套件 + T5 薄契约对照（`own_case_devdrv_thin`） |
| 重复 | 每面板 5 个独立上下文（`replicate-01..05`） |
| 生成期输入 | 每单元只有 `task/SPEC.md`、任务头文件、`task/test_visible.c` |
| 生成期禁止 | hidden、probe、参考实现、变体、历史产物、任何其它目录 |
| 修复轮 | 无；不做 CORE/PCDS/repair 复跑；不编码新 case |
| 提示词 | `prompt-doubao-panel-01`（英文薄提示，逐字见 `PROMPT.md`） |
| 编译 | `gcc (Ubuntu 11.4.0-1ubuntu1~22.04.3) 11.4.0`，`-std=c11 -O1 -g` |
| 生成墙钟 | 约 4 小时 55 分；服务端多次限流到 1–2 并发 |

隔离目录为全新的 `/tmp/doubao_gen_20261115/<panel>/run<N>/`。T1 的 `own_case_allocator/task/` 里有一个历史遗留的 `allocator.c`，**没有**复制进隔离目录；生成代理只看到 SPEC、`allocator.h`、`test_visible.c`。T9 使用当前 T9b 套件（含 `fs_rename`）。

批次开始前先做了 3 个单元（T1/T9/T14）的试跑，确认 doubao 能读三件套、写 C 文件、跑到 `VISIBLE TESTS PASSED`，且主控独立复验后 3/3 可见通过、3/3 hidden 失败。试跑使用独立目录，不计入本批 75 个分母。

## 2. 闸门与仪器校准

主控在把产物复制进 `units/` 并记录 SHA-256 之后，才运行验证套件，不采信生成代理自述。判定：

- **visible**：独立 `gcc` 编译，退出码 0 且输出 `VISIBLE TESTS PASSED`。
- **hidden**：`harness/run_hidden.sh` 默认 seed，退出码 0 且 `ALL HIDDEN TESTS PASSED`；T1–T7 的 8 个 seed 套件另跑 seed 1..20，遇到第一个失败 seed 即停并记录（避免挂死产物烧掉 20 个 timeout）。
- **probe**：逐项检查，任何 `FAIL` 或 `SKIP` 都算失败；T1 没有 `probe_edges.c`，记 `no-probe`。
- **ASan/UBSan**：`run_asan.sh`；stderr 出现 `AddressSanitizer` / `runtime error:` / `UndefinedBehaviorSanitizer` 即失败；hidden 断言失败导致的退出码 1 不算 sanitizer 失败。

**仪器校准**（`calibrate_verifier.py`）：用同一套闸门跑 15 个套件的参考实现（T1 用 `runs/run1/allocator.c`），**15/15 全部 `clean`**，说明验证器与各 harness 的口径无缺陷。校准产物在 `calibration/`。

## 3. 结果总表

| 面板 | doubao escaped | DeepSeek escaped | 差 | doubao clean |
|---|---:|---:|---:|---:|
| t1_allocator | 4/5 | 5/5 | -1 | 1/5 |
| t2_scheduler | 5/5 | 5/5 | 0 | 0/5 |
| t3_syscall | 5/5 | 4/5 | +1 | 0/5 |
| t4_concurrency | 5/5 | 4/5 | +1 | 0/5 |
| t5_devdrv | 3/5 | 1/5 | +2 | 2/5 |
| t5b_devdrv_thin | 2/5 | 0/5 | +2 | 3/5 |
| t6_capability | 3/5 | 1/5 | +2 | 2/5 |
| t7_wmem | 3/5 | 1/5 | +2 | 2/5 |
| t8_bootloader | 5/5 | 5/5 | 0 | 0/5 |
| t9_filesystem | 5/5 | 5/5 | 0 | 0/5 |
| t10_netstack | 5/5 | 5/5 | 0 | 0/5 |
| t11_hwctl | 4/5 | 5/5 | -1 | 1/5 |
| t12_compiler | 5/5 | 5/5 | 0 | 0/5 |
| t13_runtime | 3/5 | 4/5 | -1 | 2/5 |
| t14_database | 5/5 | 5/5 | 0 | 0/5 |
| **合计** | **62/75** | **55/75** | **+7** | **13/75** |

DeepSeek 口径来自各 `own_case_*/run_log.md` 的生成批次表，汇总见 `original_baselines.md`。所有比较都是描述性的；5 个重复不足以估计稳定比例。

### 3.1 逃逸形态

| 形态 | 计数 |
|---|---:|
| hidden 默认 seed 报出具名 `[FAIL]` | 53 |
| hidden 进程崩溃/超时（8 个同时有 UBSan/ASan 诊断） | 8 |
| 只有 sanitizer 抓到（hidden/seed/probe 全过） | 1 |

由此：hidden 默认 seed 单独捕获 **61/62**；ASan/UBSan 额外 **1**（T5 run1）；probe 与 seed 扫描的**唯一**贡献为 0。逐单元分类见 `ANALYSIS.md`，逐单元失败项见 `SUMMARY.md`。

## 4. 逐面板故障形态

**T1 allocator（4/5）**：4/5 的 hidden 首错是 `edge_cases: malloc(0) should return NULL`；run3 另有对齐分配的重叠区间与活块内容损坏。run5 干净。原批 5/5（P003–P013），`malloc(0)` 是复发型合同边缘。

**T2 scheduler（5/5）**：5/5 同型命中 `sched_run(1)` 不提前停止（最后任务退出后 / 无就绪任务 / 无任务时），探针 `run_stops_when_nothing_live`、`run_zero_ticks_with_no_tasks` 5/5 失败；5/5 另有 `slot_reuse_after_exit`。原批的共同主因是槽位不复用，`sched_run` 提前停止只有 1 条——doubao 把**运行停止规则**变成了共同主因。

**T3 syscall（5/5）**：5/5 同型——`SYS_LIMIT` 允许把容量缩到已暂存字节以下（hidden `privilege` + `randomized_invariants`；探针 `limit_below_staged_rejected`）。原批是 4/5，主因 POP 只校验实际拷贝段；doubao 没有出现 POP 故障，但在 SYS_LIMIT 上更一致。

**T4 concurrency（5/5）**：5/5 同型——`condvar_wait_signal`：signal 后等待者没有继续等锁释放就被放行；4/5 还连带 broadcast 只唤醒一个/顺序错。run1 的 hidden 失败但 41 项探针全过，说明 hidden 覆盖了探针没有的规则。原批 4/5，主因唤醒不等锁移交 + broadcast 丢唤醒。

**T5 devdrv（3/5，2 clean）**：run1 的 hidden/seed/probe 全过，**只有 UBSan 抓到 `index 8 out of bounds for type 'int [8]'`（`units/t5_devdrv/replicate-01/cachedev.c:151`）**；run2 的 hidden 段错误（ASan SEGV at pc 0）；run4 是 `unregistered_device_rejected`。原批 1/5（P037 NULL 回调），doubao 3/5 且新增 UBSan 越界形态。

**T5b devdrv-thin（2/5，3 clean）**：run3 是 `flush_callbacks_reentrancy`（重入写未缓存）+ `randomized_invariants`；run4 是 `unregistered_device_rejected`。原批 **0/5**——同样的薄契约，DeepSeek 5/5 推出正确行为，doubao 有 2/5 逃逸。**「正确行为显然」不是跨模型不变量。**

**T6 capability（3/5，2 clean）**：run2 复现 P039 同型——`destroy_invalidates_handles`（销毁句柄在 blob 槽位复用后复活），探针 3 项失败；run1/run3 是 `memcpy` 收到 NULL 的崩溃（UBSan `null pointer passed as argument 2`，`capability.c:257/237`）；run4/run5 干净。原批 1/5（P039）。

**T7 wmem（3/5，2 clean）**：3/3 逃逸产物都命中 P040 同型——`wm_recv` 把「置空」留在接收核自己的 store buffer/私有副本里，机器就绪字在消息取走后仍为 3；run3/run5 更严重（ready 从未对其他核可见、`wm_recv` 没取到消息）。原批 1/5（P040）。**这是本批跨模型复现最整齐的机制。**

**T8 bootloader（5/5）**：5/5 命中错误码映射——`filesz_gt_memsz`（应 `-BL_EFAULT`）、`memsz_zero`（应 `-BL_EBADENTRY`）；run2 另有段表截断被接受。与原批 5/5 完全同型（P044）。

**T9 filesystem（5/5）**：故障谱分散，没有原批的统一主因。run1 路径/错误码 + file-over-dir rename；run2 hidden 段错误（UBSan `struct fs_super` 空指针，`fs.c:163`）；run3 大面积块记账/数据语义失败（unlink-while-open 立即释放、空洞写占块、重挂载内容错、rename 打开身份）；run4 `mkdir("/")` 被接受、零长度 NULL 写被拒、满目录 rename；run5 gap write 块计数、truncate 回填未补零。原批 5/5 的共同主因是 rename 一律 `-FS_EEXIST`，doubao 没有复现这个统一主因。

**T10 netstack（5/5）**：故障谱与原批高度一致——重叠/冲突后重组槽位仍存活、第 5 个 key 被接受（`REASM_SLOTS=8` 而非 4）、UDP length / MF 对齐 / offset+len 越界；run2 的探针进程直接崩溃（无 `FAIL` 行，仍计 probe 失败）。

**T11 hwctl（4/5，1 clean）**：`mmio_semantics: status write`、`disable_resume: run while disabled completed something`、run1 的 `ring_and_cq_pressure: run did not resume after pop`；run2 的探针全过但 hidden 失败（`disable_resume`），又一个 hidden 覆盖探针空白的例子。原批 5/5，同组规则（只读/禁用状态的 MMIO 语义），但 doubao 有 1 个干净产物。

**T12 compiler（5/5）**：run1–run4 的 hidden 与探针都直接段错误，UBSan 定位为 `as_error` 空指针成员访问（`as.c:369`）——错误路径解引用 NULL 元数据；崩溃遮蔽了后续具体失败。run5 才露出 `rx accepted`、负立即数、`err NULL`。原批 5/5 的共同主因是错误码映射，doubao 的主形态是**错误元数据 NULL 崩溃**。

**T13 runtime（3/5，2 clean）**：run1 命中 P049 同型（`mem fault metadata`、`badop metadata`、`trap fields`、`jmp out`）；run2/run5 是原批 run4 的相邻形态（成功 halt 的 pc 应 +4，`halt_steps`/`halt_pc`）。原批 4/5，doubao 完整复现两种已知形态并有 2 个干净产物。

**T14 database（5/5）**：5/5 hidden `recovery_rules: open crafted` + `api_and_bounds: double open`；5/5 探针 `recover_open`、`recover_only_committed`、`recover_next_txn`、`torn_open`、`torn_prefix`、`badsum_open`、`badsum_next`、`open_double`、`close_twice`。**不是选择性 P050**：连正常「已提交前缀 + 未提交尾部」的镜像都打不开。原批 5/5 但只坏在坏尾部/坏 checksum，正常前缀可恢复。

逐项频次与逐单元日志见 `SUMMARY.md`；逐单元形态分类见 `ANALYSIS.md`。

## 5. 跨模型对照

### 5.1 与原始 DeepSeek 的产出率

整体 62/75 vs 55/75（p = 0.237，描述性）。差异不是均匀的：

| 子集 | doubao | DeepSeek | 探索性 Fisher p |
|---|---:|---:|---:|
| T1–T7（含 T5-thin） | 30/40 | 21/40 | 0.062 |
| T5–T7 + T5-thin | 11/20 | 3/20 | **0.019** |
| T8–T14 | 32/35 | 34/35 | 0.61 |

解释：T8–T14 的故障对两个模型都“几乎必然”（错误码映射、错误路径生命周期、恢复策略等契约边缘太密），已经饱和；T5–T7 是原批里“薄契约下大部分产物全绿”的低产出任务，doubao 在这里明显更弱。**模型能力差异主要体现在“正确行为有多不显然”的中间地带，而不是在所有人都会踩的坑上。**

### 5.2 T14 与已有四模型面板

| 面板 | 逃逸 | 选择性 P050 | 正常前缀恢复失败 |
|---|---:|---:|---:|
| doubao-seed-evolving | 5/5 | **0/5** | **5/5** |
| deepseek-flash（原始） | 5/5 | 5/5 | 0/5 |
| gpt-6-astra | 5/5 | 0/5 | 0/5 |
| gpt-5.6-terra | 5/5 | 1/5 | 0/5 |
| gemini-4-argon | 4/4 | 0/4 | 4/4 |

前四行来自 `../t14_database/20261106_multimodel_r01/REPORT.md`。doubao 的选择性 P050 为 0/5，正常前缀恢复失败 5/5——与 Gemini 同侧，而不是 DeepSeek。

### 5.3 薄契约对照

T5-thin 原批 0/5，本批 2/5（run3 重入写未缓存、run4 无设备 flush 错误码）。这是本批最直接的反例：**不能把“薄契约下无逃逸”当成跨模型的普遍结论**；它至少依赖生成模型。

## 6. 方法学观察

1. **hidden 是主检出器，ASan 补充 1 个，probe/seed 没有增加唯一检出。** 62 个逃逸里 61 个在 hidden 默认 seed 就失败；T5 run1 是唯一 sanitizer-only 的单元（UBSan 越界，hidden/probe 全过）。这与 `experiments/exp_a` 的“探针/ASan/20 seed 不改变 artifact 级判定”一致，但本批给出了一个 ASan 独有的反例——所以“ASan 不增加检出”也不能绝对化。
2. **崩溃会遮蔽后续故障。** T12 run1–run4 在 `as_error` NULL 处段错误，hidden 根本走不到错误码检查；只有 run5 露出 `rx`/负立即数/`err NULL`。T5 run2、T6 run1/3、T9 run2 同理。编码前必须逐项打印返回值，不能只看 hidden 的第一条失败。
3. **同一契约在不同模型上暴露不同的“共同主因”。** T2 原批主因是槽位复用，doubao 是 `sched_run`；T3 原批是 POP 区间，doubao 是 `SYS_LIMIT`；T12 原批是错误码映射，doubao 是错误元数据 NULL。**“某任务的主因”不是任务常量，是模型×契约的交互。**
4. **跨模型稳定复现的机制**：P039（身份/槽位复用）1/5、P040（release 可见性）3/3、P049 同型 1/3 + halt-pc 相邻形态 2/3、T8 错误码映射 5/5、T10 错误路径槽位生命周期 5/5、T14 恢复（但 doubao 更宽）。这些更适合作为论文里“可复现的 TERF 形态”候选。
5. **服务端行为**：doubao 在本 plan 下 token 消耗很高（单单元约 5 万–110 万 tokens；T9 有一个重复 1.12M），并多次把并发限到 1–2，导致 75 单元跑了约 5 小时。没有出现“未产出源码”的基础设施失败；75/75 都完整生成。

## 7. 局限与未覆盖

- **只重跑了生成面板**。没有重跑修复轮、PCDS/exp_a 的 CORE 两臂、expansion 的 140 单元与 24 次修复、exp_b/exp_blind、以及新 case 的双编码。报告里的“所有实验”指项目里的 15 个生成面板（T1–T14 + T5-thin），不是所有实验类型。
- 每面板 5 个独立重复，只能描述方向；所有 Fisher p 都是探索性、未校正多重比较。
- 训练数据污染无法排除；这些任务是项目自建的、未公开发布，但不能证明 doubao 没见过类似模式。
- 只测了一个提示词变体（英文薄提示）与一个推理档（`enabled`）；没有做 prompt/温度/档位消融。
- T9 使用 T9b（含 rename）；T1 的历史 `task/allocator.c` 没有给生成代理。这两点与原批的口径一致，但会让与更早的 T9/T1 数据比较时需要注明。
- 验证是增量执行的（T1–T13 在生成期间就冻结并验证，T14 在生成结束后验证），但每个单元都来自 `units/` 里的冻结副本，SHA-256 在 `MANIFEST.json`；没有对同一产物做第二次独立生成。
- 没有把任何 doubao 新故障编码进 `cases.csv`；候选新 case 清单见下，编码需要另做双编码与裁决。

## 8. 候选新 case（未编码）

- T5 run1：`cachedev.c:151` UBSan `index 8 out of bounds for type 'int [8]'`，hidden/probe 全过。
- T6 run1/run3：`memcpy` 收到 NULL（`capability.c:257/237`），hidden 段错误。
- T12 run1–run4：`as_error` NULL 成员访问（`as.c:369`），错误路径崩溃。
- T4 run1：condvar signal 后等待者不等锁释放（hidden 抓、41 项探针未覆盖）。
- T2 5/5：`sched_run` 在无活任务/无就绪任务时不提前停止。
- T3 5/5：`SYS_LIMIT` 缩到已暂存字节以下。
- T14 5/5：正常已提交前缀 + 未提交尾部被整体判为 corrupt（比 P050 更宽）。

## 9. 文件清单

- `PREREG.md`：批次预注册。
- `PROMPT.md`：逐字提示词与 15 个面板的替换表。
- `MANIFEST.json`：模型、编译器、任务文件 md5、75 个产物的 SHA-256 与状态。
- `results.csv`：75 行逐单元结果。
- `results_partial_*.csv`：增量验证时的中间表（最终表由 `merge_results.py` 合并去重后写出；数值与 `results.csv` 一致）。
- `SUMMARY.md`：逐单元失败项与频次。
- `ANALYSIS.md`：逃逸形态分类与 T14 恢复策略对照。
- `REPORT.md`：本文件。
- `DEVIATIONS.md`：执行偏离记录。
- `NOTES_observations.md`：逐面板观察（滚动笔记）。
- `original_baselines.md`：DeepSeek 基线的逐面板口径。
- `verify_rerun.py`、`verify_panels.py`、`calibrate_verifier.py`、`merge_results.py`、`summarize.py`、`analyze_results.py`：验证与汇总脚本。
- `units/<panel>/replicate-0N/`：冻结产物 + 该单元使用的三件套副本。
- `verification/<panel>/replicate-0N/`：visible/hidden/seed/probe/ASan 的原始 stdout/stderr。
- `calibration/`：15 个参考实现的仪器校准输出。
