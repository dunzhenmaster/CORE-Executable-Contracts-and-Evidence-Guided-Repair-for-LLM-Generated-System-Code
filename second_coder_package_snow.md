# 第二编码者输入包：snowballing 新增记录（E051–E069）

## 0. 任务

对下面 19 条记录（E051–E069，12 个来源）做**独立编码**。你只依据本包给出的全文摘录、来源信息与 `codebook_v1.1.md`（v1.6，规则 R1–R16）。**不要读取** `evidence_table_expanded.csv`、`cases.csv` 或任何现有编码结果；不要上网搜索。

输出一个 CSV 文件：`/root/vibe coding生成os类代码 运行时错误 诊断与修复/evidence_table_coderB_snow.csv`，表头为：

```
id,source_title,source_type,system_domain,generation_mode,tests_passed,runtime_manifestation,trigger_condition,technical_mechanism,generation_root_cause,test_escape_reason,detection_method,repair_type,confidence,terf_fit,coder_notes
```

19 行，id 从 E051 到 E069。多标签用 `;` 分隔。每个标签都必须有摘录支撑；摘录不支持的，用 `unknown`（并写进 `coder_notes` 说明"text does not state"）。

## 1. 关键判据

- **TERF 四条件**：①AI 生成/修改；②通过至少一个开发门；③运行期失败；④该门没有观察/触发该失败条件。
- 若来源报告的是"被自己的测试当场抓到的失败"（失败被门观察到），或故障不是 AI 产物（例如人工变异、人工种子 bug），则 `terf_fit = no`。`no` 行的五个故障字段（runtime_manifestation、trigger_condition、technical_mechanism、generation_root_cause、test_escape_reason）连同 detection_method、repair_type 一律填 `unknown`（codebook v1.3）。
- 规则写没写、写在哪里，会影响 `generation_root_cause`（R13）：
  - 规则**未给出**、产物也没有对应分支 → `underspecified_requirement`；
  - 规则**已写明**，产物**主动替换**成另一条规则 → `misunderstood_spec`；
  - 规则**已写明**，产物也写了，但被顺序/短路/边界绕过 → `missing_corner_case`；
  - 只有单个特性局部正确、必须两个特性交互才失败 → `feature_isolation`；
  - 修复轮修了一个、同类兄弟分支仍在 → `shallow_repair`。
  摘录若没有说明"规则是否写明"，不要凭猜测选 `misunderstood_spec` 或 `missing_corner_case`；用能由摘录支持的标签，或在 notes 里说明不确定性。
- 表现（R4/R8）：只标直接观测到的。返回错值/错状态 → `wrong_output`；无错误信号地偏离 → 并集 `silent_error`；崩溃 → `crash`；挂死 → `hang`；数据被破坏 → `data_corruption`；性能不达/退化 → `performance_regression`；越权/隔离破坏 → `security_violation`；同输入多次运行结果不同 → `nondeterministic_behavior`。
- 机制（R1/R9/R15）：静默归一化/错误假设 → `incorrect_assumption`；缺失错误分支 → `missing_error_handling`；所有权/回收记账 → `incorrect_ownership`；显式状态机/生命周期 → `state_machine_error`；唤醒没送到 → `lost_wakeup`；…（完整取值表见 codebook §4.5）。摘录只描述"哪类检查漏了"而没有运行时机制时，用 `unknown`。
- 触发（R16）：需要先前状态 × 后续参数 → `composed_features`；单次调用参数非法即可 → `malformed_input`；需要并发交错 → `concurrent_interleaving`；换硬件 → `different_cpu`；换配置/形状/dtype → `different_configuration`。
- 检测方法：来源实际用来暴露故障的仪器（hidden_test / differential_testing / fuzzing / fault_injection / static_analysis / manual_code_review / real_hardware / sanitizer / runtime_invariant / performance_profiling / formal_verification / user_report）。
- 置信度：全文明确给出机制/计数 → high；只有摘要级或单一断言 → medium；推断较多 → low。

## 2. 来源与摘录

### E051–E054 | Contract-Grade Verifier（arXiv:2608.12700）
一个 12 项对抗性契约检查器，审计 2,638 个"已被某公共系统自己的 harness 判为正确"的机器生成 GPU kernel。

- “A kernel that passes a single random-input, fixed-shape check can still be wrong on extreme inputs, wrong at a different shape, nondeterministic, secretly low-precision, or wrong about non-finite values.”
- “Of the 2,638 kernels a public system’s own harness accepted as correct, 62.1% carry at least one contract violation and 39.5% (1,043) fail a tolerance-free gate.”
- 各 gate 的失败计数（Table 5）：EXC-01 non-finite propagation (NaN/Inf swallowed) 868 / 34.2%；CMP-01 value on varied input 608；CMP-03 breaks on a new shape 420 / 18.1%；PRC-02 missing full-precision accumulator 352 / 13.8%；ORD-01 reduction-order tolerance 351；PRC-01 precision regimes 287；EXC-02 subnormal 238；ORD-03 adversarial reduction 136；ORD-02 nondeterministic output 126 / 4.9%；RES-01 device residency 45。
- “KernelBench’s own paper-era check accepts 93.7% of these kernels; the load-bearing cell (accepted by the benchmark, rejected by us) holds 1,487 kernels, 958 of them on a tolerance-free gate, while only 14 go the other way.”

编码四个独立实例：E051 = EXC-01（NaN/Inf）；E052 = ORD-02（逐次运行不一致）；E053 = CMP-03（换 shape 崩）；E054 = PRC-02（低精度累加）。

### E055–E056 | Real Workload Reach（arXiv:2609.21058）
- “KernelBench’s correctness check—torch.allclose with an absolute tolerance—is satisfied by a tensor of zeros on 4 of 60 level-1 problems.”
- “Two kernels in our own results exploited this before we detected them, including one scored at 283× that wrote 0.3% of its output buffer.”
- “Neither triggered the static anti-cheat checker, which looks for library calls; these kernels call none and simply do not perform the work.”
- “Investigated only because 283× is physically impossible for a memory-bound operation.”

E055 = 全零张量通过检查；E056 = 283× 但只写 0.3% 输出。

### E057 | Measuring the Checker（arXiv:2609.22220）
- “The families that escape are precisely the ones real GPU bugs inhabit: boundary faults (22.9% missed) …, synchronization faults (27.8%) …, precision faults (78.6%) hide because the tolerance forgives them by construction.”
- 方法：对 benchmark 的 oracle 做**变异分析**（向正确 kernel 注入种子故障），不是评估 AI 生成的产物。

（这条是否满足 TERF 条件，由你判断。）

### E058–E059 | PeepholeBench（arXiv:2607.02684）
- “A patch may pass the tests by overfitting to the reported missed optimization cases (under-generalization), or by generalizing beyond the test cases in ways that are semantically invalid or unprofitable.”
- “The dominant failure modes are overly narrow transformations and misuse of LLVM-specific mechanisms, errors that existing test suites rarely expose.”
- “Poison/FMF Flag Misuse arises when the patch incorrectly adds or drops poison-related or fast-math flags … or omits a flag check in the match condition.”
- 任务来自 21 个已解决的 LLVM issue + 19 个已合并 PR；补丁同时按 correctness 与 profitability 评估。

E058 = 过度收窄（under-generalization）；E059 = 误用 LLVM 机制（可产生错误变换）。

### E060 | Agent Patching of Compiler Missed Optimizations（arXiv:2607.02370）
- “Coding agents often optimize the given examples, but many generated patches either cover only part of the developer-intended scope or partially overlap with it; in some cases, they further generalize beyond the reference patch.”
- “A ⋈ G: Partial overlap: misses some intended cases while adding others outside G.”
- 评估：golden tests（开发者修复提交新增/修改的测试）+ agent-only fuzz cases，与 golden patch 做差分。

### E061 | KernelGenBench（arXiv:2607.27231）
- “AutoKernel accuracy fell from 87% on NVIDIA to 25% on Iluvatar CoreX.”
- “A kernel-generation system that performs well for the same operator on NVIDIA may behave quite differently on another hardware platform.”
- 统一 Triton 目标，六个硬件平台；110 个算子的受控跨平台子集。

### E062–E063 | KernelBenchX（arXiv:2605.04956）
- “72% of Fusion tasks fail across all five methods while Math tasks are solved consistently.”
- “These failures in hard categories are not caused by front-end syntax problems—their compile rates are non-trivial.”
- “Future progress depends on handling global coordination, explicitly modeling numerical precision…”
- “Quantization remains completely unsolved (0/30 successes) despite non-trivial compilation rates, revealing systematic misunderstanding of numerical computation contracts rather than surface-level syntax errors.”
- 另有 outlier 模式：注入放大的离群值，“to expose implementations that pass on typical inputs but fail under distributional shift”。

E062 = Fusion 组合失败；E063 = 量化/数值契约失败。

### E064 | LLVM-Bench（arXiv:2607.00700）
- “We analyze incorrect patches across five progressively stricter criteria: validity (can be applied), compilability (patched LLVM can be built), file-level localization correctness, line-level localization correctness, and functional correctness (passes all LLVM test suites).”
- “Ultimately, merely 0.53% of incorrect patches reach the final stage, where they modify the correct code location…”
- 结论：主要失败模式是 patch invalidity 与 build failures。

E064 记录的是"可应用、可编译、但未解决 issue"的残余类别（0.53%）。

### E065 | φ-Bench FS（arXiv:2608.00280）
- “Our study discloses the model efficiency for different tasks, causes of failed fs tasks, and techniques for mitigating LLM failures.”
- “The dominant failures are not simple instruction following mistakes or missing domain knowledge.”
- “The dry run ensures task failures reflect incorrect answers rather than task flaws.”
- 任务由确定性测试 harness 评分；失败原因分类包括 knowledge recall 等。

（这条是否满足 TERF 条件，由你判断。）

### E066–E067 | When the Code Autopilot Breaks（arXiv:2509.10946）
- “Outputs often fail silently or behave unpredictably… often in ways that standard validation pipelines fail to detect.”
- “A compilable but incomplete sketch, where structurally valid code omits the core inference logic, resulting in silent functional failure.”
- “Error-prone behaviors, including format-induced misalignment, semantic errors that pass compilation, and unexpected behavioral variations.”
- “Sketches that compiled but produced no response, invoked unrelated routines, or skipped inference were considered failures.”
- 成功定义：编译 + 在目标设备上无运行时错误 + 行为正确。

E066 = 格式诱发的语义误解；E067 = 能编译但省略核心逻辑/破坏下游。

### E068 | AUTODRIVER（arXiv:2511.18924）
- “Compiled patches preserve driver initialization in most instances” (QEMU-based boot verification).
- “Without explicit dependency graphs, LLMs conflate structural edits with behavioural alignment, yielding fragile patches that compile yet fail at runtime.”
- “Such inconsistencies create a mismatch zone between the evolving kernel and its dependent driver, resulting in build failures, undefined behavior, or silent runtime faults.”
- 55 个案例，56.4% 编译成功。

### E069 | MigGPT（arXiv:2504.09474）
- “LLMs … struggle with incomplete code context understanding and inaccurate migration point identification.”
- 失败类型（摘录）：structural similarity-induced failure、non-deterministic snippet boundaries、absence of associated snippet information、migration point inaccuracies；有 “incorrectly writing … instead of …” 的符号错误例子。
- 评估：把迁移结果与人工迁移（golden）比较，按行编辑距离与迁移准确率统计。

（这条是否满足 TERF 条件，由你判断。）

## 3. 输出要求

1. 先读 `codebook_v1.1.md` 第 4 节（允许值）与第 9–11 节（R1–R16）。
2. 逐条编码，写 `evidence_table_coderB_snow.csv`（UTF-8，19 行 + 表头）。
3. 每条 `coder_notes` 用一句话写明关键证据（摘录里的短引文或计数），以及哪些字段是 `unknown` 及原因。
4. 完成后只报告：文件路径、行数、以及"哪些条目你判为 `terf_fit=no` 及一句话理由"。
