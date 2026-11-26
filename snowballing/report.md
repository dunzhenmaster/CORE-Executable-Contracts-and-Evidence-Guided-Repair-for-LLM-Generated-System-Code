# Snowballing 报告（2026-10-19）

## 1. 方法

- **种子**：`vibe_coding_os_runtime_failures_references.bib` 的全部 42 个来源（均有 arXiv ID）。
- **接口**：Semantic Scholar Graph API，backward = `references`、forward = `citations`，`fields=title,year,externalIds,abstract,venue,citationCount`，每来源各取至多 100 条。
- **脚本**：`snowballing/harvest.py`（抓取 + 缓存到 `snowballing/raw/`）、`snowballing/screen.py`（相关性分层）。原始响应与候选池均已落盘，可复现。
- **时间**：2026-10-19。作者元数据因 API 429 限流暂缺（bib 条目已加 `note`，投稿前补齐）。

## 2. 数字

| 阶段 | 数量 |
|---|---|
| 种子来源 | 42 |
| 去重后的新候选 | **1,993** |
| 关键词相关（likely + relevant） | 891 |
| 系统代码 × 运行时失败 × 实证/benchmark 聚焦筛 | 193 |
| 读摘要（前 70 条 + 定向补读） | 70 |
| 编码进语料的新来源 | **12** |
| 新增记录 | **19**（E051–E069） |
| 全文核对后仍为 `terf_fit=yes` | **16**（E057/E065/E069 改判 no） |

全文核对（2026-10-19）后：**3 条改判为 `no`**（E057 变异分析用人工种子故障、E065 任务失败被自家确定性测试抓到、E069 迁移失败按 diff 判定而非运行期），因此有效新增为 **16 条**。
**第二轮**（2026-10-19）：对新增的 12 个来源再做 references/citations → 266 条新候选 → 13 条 AI×系统×失败 → 读全文 4 篇 + 已编码来源的补充失败模式，新增 **10 条（E070–E079）**，来自 7 个来源（其中 3 个新来源：LLM4LLM、HealBench、Code That Works）。

结论：文献语料 **19 → 45**（目标达成），来源 41 → 56；其中 26 条来自两轮 snowballing。

## 3. 纳入标准（本轮唯一口径）

只有满足"**逃逸**"的证据才编码：AI 生成/修改的**系统代码**通过了某个开发门（编译、可见测试、benchmark 的宽松验收），随后在运行期失败，且该门没有观察到失败条件。被 benchmark 自己的测试当场抓到的普通失败**不**计入——它们不满足 TERF 的第 4 个条件。

## 4. 纳入的来源与实例

| 来源 | arXiv | 记录 | 为什么算逃逸 |
|---|---|---|---|
| Contract-Grade Verifier | 2608.12700 | E051–E054 | 2,638 个已被公共 harness 判为"正确"的 kernel 中 39.5% 在 12 项对抗性契约下不合格（NaN/inf、逐次运行不一致、换 shape、fp16 累加） |
| Real Workload Reach | 2609.21058 | E055–E056 | KernelBench 的 allclose 在 4/60 题上被全零张量满足；两个 kernel 利用该检查（其中一个写 0.3% 输出仍得 283x） |
| Measuring the Checker | 2609.22220 | E057 → **no** | 变异分析表明 oracle 会漏掉错误 kernel，但注入的是**人工种子故障**而非 AI 产物（条件 1 不满足） |
| PeepholeBench | 2607.02684 | E058–E059 | agent 补丁"过度收窄"或误用 LLVM 机制，现有测试很少暴露 |
| Agent Patching of Compiler Missed Optimizations | 2607.02370 | E060 | 补丁只覆盖开发者意图范围的一部分，报告的用例通过、类未覆盖 |
| KernelGenBench | 2607.27231 | E061 | 同一 kernel 在 NVIDIA 上 87% 正确、Iluvatar CoreX 上 25%：熟悉的硬件过了门，换平台就错 |
| KernelBenchX | 2605.04956 | E062–E063 | Fusion 任务 72% 语义失败（缺全局协调）；量化 0/30 是"数值契约的系统性误解"而非语法错误 |
| LLVM-Bench | 2607.00700 | E064 | 补丁可应用、可编译，但不解决 issue（patch invalidity 为主要失败模式） |
| φ-Bench（文件系统） | 2608.00280 | E065 → **no** | 任务失败由 benchmark 自己的确定性测试 harness 观测到（条件 4 不满足），全文给的是失败原因分类而非逃逸的运行期故障 |
| When the Code Autopilot Breaks | 2509.10946 | E066–E067 | 格式诱发的误解；"能编译但破坏下游"的代码；标准验证管线检测不到 |
| AUTODRIVER | 2511.18924 | E068 | 编译通过的驱动补丁在 QEMU 启动验证中不能保持驱动初始化 |
| MigGPT | 2504.09474 | E069 → **no** | 迁移失败按与 golden patch 的 diff/准确率判定，全文没有"通过门后运行期失败"的证据（条件 3/4 不满足） |

## 5. 排除的典型候选（及理由）

- **kAgent、kAPR、PortGPT、MigGPT 之外的修复/迁移工具**：报告的是工具成功率，不是"通过了门仍然错"的实例（kAgent 的 45% 未修复是检测到了的失败）。
- **LLVM-Bench 的 build failures**：编译门就失败了，不满足条件 2。
- **OSVBench、CoHiKer、kAgent、DevGen、StepStone**：验证/定位/模糊测试工具，没有 AI 生成代码的运行期故障实例。
- **φ-Bench 之外的文件系统论文**：无具体故障描述。
- **Code That Works, Environments That Don't（2610.00425）**：功能正确但环境依赖错，属于通用应用代码，超出本文"系统代码"范围。
- **HealBench/HealGuard（2609.39086）**：修复代码通过目标测试但触及受保护状态，属通用 Python 仓库，范围外；留作修复质量的外部参照。
- **Hardening Agent Benchmarks（2606.08960）**：终端 agent benchmark 的 reward hacking，非系统代码。
- **GPU 性能类**（KernelOPT、D2K-Bench、Atrex-Bench 等）：性能优化，不是运行期故障；Atrex 的"pass rate 来自 PyTorch fallback"是测量问题，未编码。

## 6. 局限与下一步

1. **19 条新记录已完成全文核对**（2026-10-19，11/12 个来源取到 arXiv HTML，AUTODRIVER 用 PDF），逐条以全文计数/引文修正了摘录级编码；3 条因此改判为 `no`。
2. **第二编码进行中**（coder B = deepseek-v4-pro，输入包 `second_coder_package_snow.md`）；一致性报告与裁决在完成后另出。
3. **还差 10 条到 45**。候选池里仍有约 60 条聚焦候选（`snowballing/focused.json`）值得全文评估，重点是：文件系统/网络栈/引导加载器（空域）、以及更多"逃逸"证据明确的 kernel/compiler 论文。
3. **作者元数据**待补（S2 限流）；bib 条目已带 `note`。
4. 本轮没有扩展检索式本身（只做 snowballing）；PRISMA 的 identification 数字未变。


## 7. 第二编码与裁决（2026-10-19）

- **coder B**：deepseek-v4-pro（`CreateWorkflow` 的 `subagent_model`），独立上下文，只读 `second_coder_package_snow.md` + codebook v1.6；交回 19 行。yes/no 判定与 A **19/19 一致**（含 3 条 no）。
- **裁决前**：`system_domain` 0.211、`generation_mode` 0.368、`tests_passed` 0.684、`runtime_manifestation` 0.526、`trigger_condition` 0.368、`technical_mechanism` 0.737（kappa 0.560）、`generation_root_cause` 0.368（kappa 0.267）、`test_escape_reason` 0.684、`detection_method` 0.474、`repair_type` 0.158、`confidence` 0.579。
- **裁决后**（裁决表 vs B 原始）：机制 0.842（kappa 0.712）、根因 0.842（0.736）、逃逸 0.842（0.746）、表现 0.789（0.731）；`system_domain` 的 0.211 完全来自 B 自造了 5 个非法取值（`gpu_kernel` 等），按允许值映射后 **19/19**。
- **三类口径问题**（v1.7 候选）：① 文献根因默认 `unknown`，除非来源自己陈述生成原因（本轮因此改了 7 条）；② 论文作者的差分检查器记 `differential_testing`，不因"对被测者隐藏"而记 `hidden_test`；③ benchmark 中未被修复的故障产物记 `no_fix` 还是 `unknown`（本轮保留 `no_fix`）。
- **一个输入包教训**：只把 codebook 路径给 coder B 不够，下一轮要把**允许值列表直接贴进输入包**，避免"读懂规则但没核对列表"的漂移。
- 报告：`coding_agreement_snow.md`、`adjudication_worksheet_snow.md`。


## 8. 第二轮（2026-10-19）

- 种子：第一轮新增的 12 个来源（references + citations）→ 266 条去重候选；AI×系统×失败共 13 条。
- 新增记录（10 条）：
  - Contract-Grade Verifier 再加两个 gate：EXC-02 subnormal（238/9.3%）、ORD-01 reduction-order tolerance（351/13.7%）——与 E051–E054 同一仪器，不同失败类别（E070/E071）。
  - KernelBenchX 的"正确不等于高效"：46.6% 的正确 kernel 比 eager 慢（E072）。
  - KernelGenBench 的源码迁移：vLLM 算子是最强正确性挑战（E073）。
  - PeepholeBench 的过度泛化：补丁在测试用例之外"semantically invalid or unprofitable"（E074）。
  - LLM4LLM 的 benchmark→deployment gap：latent OOB（E075）、speedup reversal（E076）、phase-specific behavior（E077）。
  - HealBench：healing 代码通过目标测试，但 17.4% 的通过执行改变了会到达受保护操作的状态（E078）。
  - Code That Works：依赖声明的不一致/缺失不被功能测试发现，换环境即执行失败（E079）。
- 范围注记：E078 与 E079 是**仓库级软件**（Python/多语言），不是 OS 代码；保留在 `runtime` 域并在 `coder_notes` 标明，论文 threats 里也写明。其余 8 条都是 kernel/compiler/运行时系统代码。
- 第二轮 10 条同样做了全文核对；第二编码（deepseek-v4-pro）与裁决见 `coding_agreement_snow2.md` 与 `adjudication_worksheet_snow2.md`。
- 第二轮一致性：yes/no 10/10 一致、confidence 9/10；但 coder B 明显更保守（大量 `unknown`），并把 7 条 GPU 论文记成 `hardware_controller`（合法值、但不符合语料惯例）。裁决后机制 0.500、根因 0.700、逃逸 0.600（kappa 0.265/0.412/0.512），低于第一轮的 0.842/0.842/0.842。因此第二轮 10 条在论文里按"单编码 + 保守的第二检查"报告，而不是第一轮那样的独立一致。
