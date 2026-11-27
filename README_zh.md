# CORE — 面向 LLM 生成系统代码的可执行契约与证据引导修复

[English](README.md) | **简体中文**

> LLM 生成的操作系统类代码（allocator、调度器、内核、驱动、文件系统）**经常通过全部可见测试，却仍然是错的**。本仓库是 **CORE** 这条研究线的完整实验产物：对这类故障的实证研究、一套可复用的分类法，以及一条"契约先行"的检出与修复流水线。

**状态：** 研究进行中，论文撰写中。以下所有数字都由本仓库内的文件重新计算得到，不引用任何记忆中的结论。

---

## 1. 研究问题

编码 agent 极擅长把测试套件刷绿。在系统级任务上，"全绿"只是一个**弱信号**：它只走合法输入、一种交错、一种配置。真正要紧的缺陷藏在可见测试从不进入的空间里——错误路径、容量边界、身份复用、弱内存可见性、损坏尾部的恢复。

我们给这类故障一个精确定义：

**TERF — Test-Escaping Runtime Fault（测试逃逸运行时故障）**，须同时满足四条：

1. 代码由 LLM 或编码 agent 生成（或被其主动修改）；
2. 它通过了至少一道开发或测试门；
3. 它在运行时发生故障；
4. 它通过的那道门无法发现该故障。

研究对象是**逃逸**，而不只是 bug。这正是本仓库为每个案例同时保留"漏掉它的那道门"和"抓住它的那道门"的原因。

---

## 2. CORE 是什么

`CORE` = **C**ontract · **O**bservable construction · **R**untime evidence · **E**volution（契约 · 可观测构造 · 运行时证据 · 演进）。

四条原则，按固定顺序执行：

> 先有契约，再写代码。先有证据，再谈信任。先跑小可观测切片，再做完整系统。先积累失败知识，再进入下一轮生成。

```
薄 prompt + 弱可见测试
        │
        ├─ A0  baseline       → 生成
        └─ A1  + contract.md  → 生成        ← 唯一的自变量
                 │
                 ▼
   独立闸门（实现者始终看不到）
   visible → hidden 套件 → 逐项探针 → ASan/UBSan → 20 seeds
                 │ 失败
                 ▼
   EVIDENCE.md   失败项 · 观测 vs 期望 · seed · 复现器
                 │
                 ▼
   A2  全新上下文的修复 agent（只允许改实现）
                 │
                 └──► 重跑全部闸门 ──► 最终产物
```

两个设计选择让它成为一次**测量**而非一个工具：

- **两组实验之间唯一的变量是契约**；
- **闸门由实验主控重新跑**，被测模型的自述一律不作数。

---

## 3. 主要结果

### 3.1 可执行契约与大幅提升相关 —— 在六个独立模型上

4 个任务族 × 每格 5 个独立上下文。`A0` = 只给薄 prompt；`A1` = 同一任务再加 `contract.md`；`A2` = 对 A1 失败产物做证据引导修复。*全闸门通过*指 hidden 套件 **+** 逐项探针 **+** sanitizer **+** seed 扫描全部干净。

| 模型（每批单模型，探索性） | A0 baseline | A1 contract | A2 + 修复 | Fisher p (A0→A1) |
|---|---:|---:|---:|---:|
| Doubao-seed-evolving | 3/20 | **20/20** | 20/20† | 2.6e-8 |
| GPT-6.1-sol | 12/20 | **20/20** | 20/20† | 0.0033 |
| GLM-5.3-flash | 3/20 | 17/20 | 19/20 | 1.9e-5 |
| MiniMax-M3.1-Flash | 4/20 | 16/20 | 19/20 | 3.6e-4 |
| Qwen4-Max | 6/20 | 14/20 | 19/20 | 0.026 |
| Kimi-K2.8-preview | 1/20 | 10/20 | 18/20 | 0.0033 |

`† A1 已经 20/20 全过，因此没有派发修复单元——此处的 A2 等于 A1。这是天花板效应，不能当作修复器有效的证据。`

每格 `n = 5`。6 个新批次的**合计** A0→A1 Fisher 检验全部显著（**未做多重比较校正**）；但逐任务检验弱得多（GLM 的 T1 p=0.17、Qwen 的 T1 p=0.44）。因此我们报告的是**方向**，不是单模型的显著性主张，也不外推到某个模型家族。另有 2 个 DeepSeek 面板更早跑过同一协议（legacy，允许 2 轮修复）：v4-pro 2/20 → 17/20 → 20/20；flash 6/20 → 12/20 → 20/20，合计 p=0.11（不显著）。

反例被刻意保留，因为它们是这个结论诚实的边界：

- MiniMax：契约臂在 T6 上**比基线更差**（4/5 → 3/5）。
- DeepSeek-flash：两个负向格子——T4 1/5 → 0/5，T6 5/5 → 4/5。
- Qwen：契约下 T1 2/5、T4 2/5，即契约救不了一个不按契约实现的模型。

"契约先行"**不是**逐任务单调增益，也不是万能。

### 3.2 契约在**修复阶段**同样有效（在冻结的失败产物上）

同一批失败产物，两个修复臂，各一轮：

| 修复模型 | 无契约 | 有契约 | 配对 McNemar |
|---|---:|---:|---|
| deepseek-flash | 10/32 | **25/32** | b=15, c=0, p=1e-4 |
| GPT-6.1-sol | 19/32 | **27/32** | b=8, c=0, p=0.0078 |

### 3.3 完整生成矩阵：2 模型 × 7 任务族 × 5 上下文 = 140 个单元

| | v4-pro baseline | v4-pro CORE r0 | v4-pro final | flash baseline | flash CORE r0 | flash final |
|---|---:|---:|---:|---:|---:|---:|
| 7 任务族 | **10/35** | **31/35** | **35/35** | **15/35** | **27/35** | **35/35** |

round 0 对 baseline——v4-pro：b=23, c=2（p=1.9e-5）；flash：b=14, c=2（p=0.0042）。两模型的 CORE final 均达 35/35。

### 3.4 配对消融：到底是哪个组件在起作用？

15 对 baseline/CORE 配对运行，预先注册于 [`rq6/prereg.md`](rq6/prereg.md)：

| 实验臂 | 最终闸门通过 |
|---|---:|
| 薄 prompt（baseline） | 6/15 |
| 仅加契约 | 9/15 —— p=0.45，**不显著**，且依任务而变 |
| 契约 + 证据引导修复 | **15/15** —— p=0.031 |

探针失败数 **13 → 0**（精确 Wilcoxon p=0.0156）。关键在于，更细的判定器带来的是**定位能力，而非检出能力**：只要 hidden 套件通过，seed 扫描、探针、sanitizer 也一律通过。这是对我们"判定器新颖性"的负面结果，我们照实作为负面结果报告在 [`experiments/exp_a`](experiments/exp_a)。

### 3.5 跨域发现：模型知道"要拒绝"，但不知道"该返回哪个错误码"

在三个独立设计的域——bootloader（T8）、hardware controller（T11）、compiler（T12）——**15 个基线产物全部**写出了拒绝分支、正确校验了条件，然后返回了**错误的错误码**（容量溢出 → `EINVAL` 而非 `ENOSPC`，等等）。可见测试只走合法路径，所以这整个类别对它完全不可见。这是关于契约质量的结论，不是三个孤立 bug —— 见 [`CROSS_DOMAIN_FINDINGS.md`](experiments/expansion/CROSS_DOMAIN_FINDINGS.md)。

---

## 4. 仓库结构

```
own_case_*/              15 个自建任务套件（T1–T14 + 1 个薄契约对照）
  task/                    薄 prompt：SPEC.md + 头文件 + 弱可见测试
  harness/                 强 oracle：隐藏套件、逐项探针、run_*.sh
  reference/               标定用的正确实现
  variants/                ≥4 个单点破坏变体，每个都被其目标测试抓住
  runs/                    归档的生成产物
  CALIBRATION.md           证明 harness 能抓住每一类目标故障
  run_log.md               逐批次记录，含负面结果

experiments/             消融、盲测研究、跨模型复跑
  exp_a/                   契约 / 判定器 / 修复 三因子分解
  exp_b/                   普通强有状态测试器 vs CORE 义务
  exp_c/                   在封存预注册审计集上的修复可靠性
  exp_blind/               全新上下文 agent 盲写测试器（oracle 泄漏对照）
  expansion/               预注册的 140 单元矩阵、复跑、批次报告

rq6/                     预注册的 baseline-vs-CORE 配对实验
codebook_v1.1.md         TERF 编码手册（v1.6，规则 R1–R16）
evidence_table_*.csv     文献语料：79 条编码记录 → 45 条 terf_fit=yes
own_case_allocator/cases.csv   一手语料：39 条 TERF，覆盖 11 个域
```

上表每个结论背后都有一份 CSV 或 `REPORT.md`。因约定缺口或流程偏离而受影响的批次一律归档并明确标注**不计入语料**（`runs_convention_gap/`、`runs_protocol_deviation/`）。

---

## 5. 一分钟复现

只需 `gcc` 与 `bash`。无需构建系统、无依赖、无网络。

```bash
git clone https://github.com/dunzhenmaster/CORE-Executable-Contracts-and-Evidence-Guided-Repair-for-LLM-Generated-System-Code
cd CORE-Executable-Contracts-and-Evidence-Guided-Repair-for-LLM-Generated-System-Code/own_case_bootloader/harness

# 1. 正确实现必须通过全部隐藏检查
./run_hidden.sh ../reference/boot.c            # → ALL HIDDEN TESTS PASSED

# 2. 单点破坏的变体必须被抓出
./run_hidden.sh ../variants/filesz_gt_memsz.c # → 1 HIDDEN TEST(S) FAILED
```

每个套件都提供同样的三个入口：`run_hidden.sh <impl.c> [seeds…]`、`probe_edges.c`（每条契约规则一项检查）、`run_asan.sh <impl.c>`。这正是实验主控使用的协议，因此报告中的任何数字都能在本地重新导出。

---

## 6. 语料与方法

- **一手语料：** 39 条 TERF，全部来自单一模型（`deepseek-flash`），覆盖 12 个目标 OS 域中的 11 个。语料是**设计上单模型**的：更早的 50 条表混合了三个模型，所以它是通过**重新跑闸门并重新编码重建**的，不是原地改标签。旧表已归档而非删除——见 [`DSFLASH_REBUILD_20261124.md`](DSFLASH_REBUILD_20261124.md)。
- **文献语料：** 来自 56 个来源的 79 条编码记录，其中 45 条 `terf_fit=yes`（来自其中 23 个来源）。两轮 snowballing（42 个种子 → 1,993 条候选），逐篇全文核对。
- **编码：** 一份写定的编码手册（16 条边界规则），对每个案例在四个正交维度上编码——运行时表现、技术机制、生成根因、测试逃逸原因——外加修复类型与检出方式。编码者分歧逐字段裁决并留决策日志，绝不静默平均。
- **公平性纪律：** 只有主控独立复跑能复现的案例才编码；契约措辞宁可修订也不允许产生"硬币抛掷型"失败；被约定缺口污染的批次一律作废。

---

## 7. 我们不会粉饰的局限

- 每格 `n = 5`。跨模型主张是方向性的；只有一批单独显著。
- `device_driver`（T5）在 `deepseek-flash` 上产出**零条**一手案例。这是预注册的负面结果，因此语料覆盖 **11/12** 个域，而非 12/12。
- 修复可靠性实验臂跑在**旧的** allocator 产物上，尚未在重建后的语料上重跑。
- 真人双编码在类别字段上一致性强（`terf_fit` κ=1.0），但在机制（κ=0.27）与根因（κ=0.05）上很弱。最终表是**裁决后的混合值**，不是纯真人编码；两份原始编码表都保留，使分歧可审计。
- 被测模型的隔离靠提示词约束，不是沙箱。

---

## 8. 从这里往下看

| 你想了解… | 读 |
|---|---|
| 故障分类法与编码规则 | [codebook_v1.1.md](codebook_v1.1.md) · [evidence_table_schema.md](evidence_table_schema.md) |
| 任务契约的机器可读形式（YAML） | [contracts/README.md](contracts/README.md) · `contracts/yaml/` |
| 流水线设计 | [harness_design.md](harness_design.md) |
| 最强的单项结果 | [rq6/results.md](rq6/results.md) · [MATRIX.md](experiments/expansion/MATRIX.md) |
| 跨模型复现报告 | [experiments/expansion/reruns/](experiments/expansion/reruns/) |
| 当前语料与变更口径 | [DSFLASH_REBUILD_20261124.md](DSFLASH_REBUILD_20261124.md) · [corpus_gap_report.md](corpus_gap_report.md) |
| 文献综述 | [vibe_coding_os_runtime_failures_review_zh.md](vibe_coding_os_runtime_failures_review_zh.md) |
| 完整文件索引与内部交接 | 见下文第 9 节 · [HANDOFF.md](HANDOFF.md) |

---

## 9. 完整文件索引

> **2026-11-24 P 语料重建：** `own_case_allocator/cases.csv` 已替换为 39 条**全部 `deepseek-flash`** 的一手语料；旧的 50 条混合模型表归档为 `own_case_allocator/cases_archive_mixed_models_20261124.csv`。重建口径、旧→新 ID 对照、丢弃的旧案例和论文数字影响见 [`DSFLASH_REBUILD_20261124.md`](./DSFLASH_REBUILD_20261124.md)。本文件中按旧 P001–P050 叙述的段落属于重建前历史，不能和新表混用。

### 先看什么

- 如果想知道 `terf_fit`、`runtime_manifestation`、`technical_mechanism` 等字段的含义：看 [codebook_v1.1.md](./codebook_v1.1.md)
- 如果想知道证据表每一列的完整定义和编码规则：看 [evidence_table_schema.md](./evidence_table_schema.md)
- 如果想知道目前写了哪些证据：看 [evidence_table_expanded.csv](./evidence_table_expanded.csv)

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

### 推荐阅读顺序

1. `codebook_v1.1.md`
2. `evidence_table_schema.md`
3. `evidence_table_expanded.csv`
4. `coding_agreement_report.md` 第 9 节（E031–E050 编码质量结论）
5. `adjudication_worksheet_E031E050.md`
6. `taxonomy_draft.md`
7. `harness_design.md`

## 引用

论文撰写中。在此之前，请按 URL 引用本实验产物：

```bibtex
@misc{core_terf_artifact,
  title        = {CORE: Executable Contracts and Evidence-Guided Repair for
                  LLM-Generated System Code},
  author       = {{dunzhenmaster}},
  year         = {2026},
  howpublished = {\url{https://github.com/dunzhenmaster/CORE-Executable-Contracts-and-Evidence-Guided-Repair-for-LLM-Generated-System-Code}}
}
```

## 许可证

尚未声明 —— 分发前请联系仓库所有者。
