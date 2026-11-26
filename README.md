# Vibe Coding OS 运行时故障研究文档索引

> **2026-11-24 P 语料重建：** `own_case_allocator/cases.csv` 已替换为 39 条**全部 `deepseek-flash`** 的一手语料；旧的 50 条混合模型表归档为 `own_case_allocator/cases_archive_mixed_models_20261124.csv`。重建口径、旧→新 ID 对照、丢弃的旧案例和论文数字影响见 [`DSFLASH_REBUILD_20261124.md`](./DSFLASH_REBUILD_20261124.md)。本文件中按旧 P001–P050 叙述的段落属于重建前历史，不能和新表混用。

## 先看什么

- 如果想知道 `terf_fit`、`runtime_manifestation`、`technical_mechanism` 等字段的含义：
  - 看 [codebook_v1.1.md](./codebook_v1.1.md)
- 如果想知道证据表每一列的完整定义和编码规则：
  - 看 [evidence_table_schema.md](./evidence_table_schema.md)
- 如果想知道目前写了哪些证据：
  - 看 [evidence_table_expanded.csv](./evidence_table_expanded.csv)

## 文件分类

### 研究方法

- `systematic_review_protocol.md`：搜索库、关键词、纳入排除标准、PRISMA 流程。
- `codebook.md`：编码手册 v1.0，旧版。
- `codebook_v1.1.md`：编码手册，当前使用 **v1.6**（文末第 9 节 v1.4、第 10 节 v1.5、第 11 节 v1.6 补充，含机制/根因/表现边界规则 R1–R16）。
- `evidence_table_schema.md`：证据表字段说明。
- `coding_agreement_report.md`：第一轮和第二轮编码的分歧分析。
- `adjudication_worksheet_E031E050.md`：E031–E050 双编码分歧的逐条裁决工作表。
- `prisma_flow.md`：PRISMA 检索执行记录与真实命中数。
- `second_coder_package.md`：第二编码者独立编码的输入包（12 条案例描述 + 模板）。
- `task_selection_criteria.md`：自建任务的选型标准（硬性要求、域/机制空缺、数量目标；含实测的"规格厚度决定逃逸率"结论）。

### 证据数据

- `evidence_table.csv`：12 条种子证据，旧版。
- `evidence_table_second_coder.csv`：12 条案例的第二编码者版本。
- `evidence_table_coderB_v1.1.csv`：12 条案例的 v1.1 独立重编码（编码者 B）。
- `evidence_table_expanded.csv`：50 条扩展证据，当前主证据表（E001–E050）。
- `evidence_table_expanded_coderB_v1.1.csv`：扩展表 E013–E030 的 v1.1 独立重编码（编码者 B）。
- `evidence_table_expanded_coderB_v1.1_E031E050.csv`：扩展表 E031–E050 的 v1.1 独立重编码（编码者 B，基于 arXiv 摘要）。

### 自建 case 实验

- `own_case_allocator/`：mini allocator 的 pilot 实验目录。`task/` 给 coding agent（可见测试），`harness/` 给自己跑隐藏测试，抓到一条可见测试漏掉的 bug 就是一条新的一手 TERF。生成批次 Run 3–7 与修复阶段（`repair_stage/`，含 results.md）见其 run_log。
- `own_case_allocator/` 的 P 系列（P001–P014）双编码：`second_coder_package_P.md`（第二编码者输入包）、`cases_coderB.csv`（编码者 B 独立编码）、`coding_agreement_P.md`（一致性报告）、`adjudication_worksheet_P.md`（分歧裁决）；codebook 相应升级到 v1.4。
- `cases.csv` 是全部一手 case 的主表（**重建后 P001–P039，全部 deepseek-flash**）。重建前的 P001–P050 双编码与裁决文件（`coding_agreement_*`、`adjudication_worksheet_*`、`cases_ai_coded.csv`、`cases_human_coded.csv`）是按旧 ID 组织的历史记录，不能直接用于新表；见 `DSFLASH_REBUILD_20261124.md`。
- `own_case_scheduler/`：第二个任务套件（T2，确定性 step-function 调度器）。`task/` 给 agent（薄 prompt + 弱可见测试），`harness/` 是强 oracle（6 项测试 + 逐项边界探针 `probe_edges.c`），`reference/` 是标定用正确实现，`variants/` 是 4 个单点破坏变体；标定结论见 `CALIBRATION.md`。生成批次已完成：薄条件 10 条 TERF（P015–P024），厚条件消融 0 条；其 P015–P024 的双编码与裁决见其 `run_log.md`。
- `own_case_syscall/`：第三个任务套件（T3，模拟系统调用层：用户地址空间 + 寄存器 ABI + 暂存缓冲区 + 特权位）。结构同上（`task/`、`harness/` 含 6 项测试与逐项探针、`reference/`、`variants/`、`CALIBRATION.md`）。生成批次产出 6 条 TERF（P025–P030，新域 `syscall_abi`、一手语料首发 `misunderstood_spec`＝规格写明而生成物理解错），并记录了 3 处"硬币抛掷型规则"的发现与修正（`run_log.md`）；`runs_pilot_ambiguous/` 是修订前头文件下的消歧试点，不计入语料。P025–P030 的第二编码待做。
- `own_case_concurrency/`：第四个任务套件（T4，**确定性并发内核**：一次一步的调度 + 锁/条件变量/join，**无线程**，用显式交错保证可复现）。结构同上。生成批次产出 6 条 TERF（P031–P036，`os_kernel` 域、首发 `lost_wakeup` 与 `hang`）：唤醒路径不等锁移交（`state_machine_error`）与 broadcast 丢唤醒（`lost_wakeup`→`hang`）。两个方法论记录见其 `run_log.md`：一次"隔离目录未预先创建"的流程偏离已重跑纠正；以及**负面结果**——互斥本身从未被破坏（独立竞态探针 11/11 干净），故 `race` 仍无一手实例。`runs_protocol_deviation/` 为偏离批次，不计入语料。
- `own_case_devdrv/`：第五个任务套件（T5，块设备的 write-back 缓存 + 32 位寄存器 + 完成回调；调用方扮演设备、可直接改设备内存＝DMA）。目标空缺是 `stale_cache` / `wrong_abi_width` / `interrupt_reentrancy` 与 `device_driver` 空域；harness 标定四类目标故障均有定向测试（`CALIBRATION.md`）。生成批次产出 **1 条 TERF**（P037：NULL 回调被存下并在 flush 时调用→段错误），因为为使契约公平而分三轮补齐了约定（详见其 `run_log.md`）。`runs_convention_gap/` 为约定缺环批次，不计入语料。
- `own_case_devdrv_thin/`：T5 的**薄契约对照实验**（同一个任务，头文件只写"可观测的功能保证 + 环境事实"，删掉全部实现规则）。标定同构（4 个变体全部定向检出，含"先读→DMA→再读"判别用例）。**结果 0 条 TERF**：5/5 实现都从功能保证推出了我在厚契约里写明的实现规则。结论是方法学产出——**措辞不是杠杆，真正的变量是"正确行为有多不显然"**（见其 `run_log.md` 与 `task_selection_criteria.md` 第 12 条）。本任务不进语料。
- `own_case_capability/`：第六个任务套件（T6，**微内核式能力/对象所有权**：任务＝主体、blob 归创建者、能力＝任务局部令牌、权利收窄授予、传递撤销级联、销毁的失效永久性）。目标空缺是 `security_violation` / `privilege_escape` / `use_after_free`。结构同上（`task/`、`harness/` 含 6 项测试 + **98 项逐项探针** + `run_hidden/run_batch/run_asan` + `variants/make_variants.py`、`reference/`、`variants/`、`CALIBRATION.md`、`run_log.md`）。生成批次（5 seed，模型 deepseek-flash）产出 **1 条 TERF（P039）**：`cap_blob_destroy` 的失效清扫在循环里读被就地改成 `-1` 的别名 `e->blob`，只释放了调用者自己那格，其它任务的能力存活，并在后续 `cap_blob_create` 复用同一 blob 下标时"复活"→ 跨主体读**并写穿**了属主的新对象（`use_after_free` + `data_corruption;security_violation`）。`runs_convention_gap/round1-2` 是**两轮约定缺口作废批次（10 个产物，不计入语料）**：薄契约下"句柄是令牌还是下标""`rights==0`""越权授予用哪个错误码"三类必须钉死；最险的一轮里 5/5 产物**都正确拒绝了越权**、只是错误码用了 `-CAP_EINVAL`，而隐藏套件的失败文字看着像"越权没拦住"——**编码前必须逐个打印返回值核对语义**（见其 `run_log.md` 第 4 节）。

- `own_case_wmem/`：第七个任务套件（T7，**确定性弱内存机器 + mailbox**：每核一个 store buffer、一个可**按地址**推进缓冲的 interconnect（`wm_publish`）、`wm_mem` 观察口、四个 mailbox）。目标空缺是 `missing_memory_barrier` 与 `race` 的弱内存形态。做法是把重排序做成**驱动可显式施加的动作**——"驱动先把 flag 推给别的核、再把 payload 留在缓冲里"是合法交错，于是"忘了在 payload 与 flag 之间排出顺序"变成逐调用可判定的故障（这与 T4"一次一步"模型观测不到竞争形成对照）。结构同上（`task/`、`harness/` 含 6 项测试 + **70 项逐项探针**、`reference/`、`variants/make_variants.py` 生成 5 个变体、`CALIBRATION.md`、`run_log.md`）。生成批次（5 seed，deepseek-flash）产出 **1 条 TERF（P040）**：`wm_recv` 把"置空"留在接收核的 store buffer 里从不 publish，于是**机器的就绪字**在消息被取走后仍是 3——任何以"槽里的字"为准的核仍看到一条就绪消息（`missing_memory_barrier`，本项目首批一手实例）。`runs_convention_gap/round1-2` 是**两轮约定缺口作废批次（10 个产物，不计入语料）**，两轮都来自"谁负责推进可见性"的硬币抛掷：round1 五份产物都直接写 committed 内存绕过弱内存语义，round2 五份都把消息私存在层内、以私有表替代共享状态——**"行为看着对"不等于"契约要求的那个可观测对象对了"**（见其 `run_log.md` 第 4 节）。

- `own_case_bootloader/`：第八个任务套件（T8，**bootloader 镜像加载器**：12 字节头 + 16 字节段描述 + 数据/BSS，校验入口、范围、重叠与错误优先级）。标定：参考隐藏 7/7、探针 40/40、5 个变体全部可见通过且被定向抓住。生成批次（5 seed，deepseek-flash）**5/5 可见通过、5/5 隐藏失败**，共同故障是错误码映射（`filesz>memsz` 应 EFAULT 却返回 EINVAL 等）→ 编码 **P044**。`bootloader` 域由"两侧皆无"转"仅一手"。

- `own_case_filesystem/`：第九个任务套件（T9，**tiny in-memory file system**：image 内 inode/目录项/块位图 + 打开句柄 + 精确块记账；目标是 `file_system` 空域）。标定：参考隐藏 7/7、探针 199/199、7 个变体全部可见通过且被定向抓住（身份、块泄漏、补零、ENOSPC 原子性、错误码、mount EBUSY）。生成批次（5 seed，deepseek-flash）**5/5 干净**（可见、隐藏默认 + 20 seed、199 探针、ASan，另加对抗性补充检查）→ **0 条 TERF**，是 T5 薄契约之后的第二个负面结果。复验中修掉 4 处测试侧口径缺陷（零长度写的 off 边界、`rmdir("/")` 错误码、句柄值空间、测试顺序污染），均不计为产物缺陷。详见其 `run_log.md` 与 `CALIBRATION.md`；若要继续填该域，下一步是 T9b（rename 覆盖打开目标 / hard links）。

### 分类与设计

- `taxonomy_draft.md`：第一版 TERF taxonomy 草案。
- `harness_design.md`：CORE harness 模块、接口和指标。

### 文献

- `vibe_coding_os_runtime_failures_review_zh.md`：中文调研报告。
- `vibe_coding_os_runtime_failures_references.bib`：BibTeX 文献库。

### 工具脚本

- `compute_coding_agreement.py`：计算两份编码表的简单一致率与 Cohen's kappa。
- `analyze_corpus_gaps.py`：语料覆盖/空缺分析（分层分布、两侧皆无的取值、取值漂移检查、一手产出率），输出 `corpus_gap_report.md`。

## 推荐阅读顺序

1. `codebook_v1.1.md`
2. `evidence_table_schema.md`
3. `evidence_table_expanded.csv`
4. `coding_agreement_report.md` 第 9 节（E031–E050 编码质量结论）
5. `adjudication_worksheet_E031E050.md`
6. `taxonomy_draft.md`
7. `harness_design.md`
