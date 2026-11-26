# 自建 case 运行记录

## Run 1: allocator-v1（baseline）

- 日期：2026-10-11
- 条件：baseline（agent 只看到 `task/SPEC.md`、`task/allocator.h`、`task/test_visible.c`）
- agent：外部 coding agent（model: glm-5.3-flash，framework: ZCode）
- 产物：`task/allocator.c`（7216 字节）
- 可见测试：PASS（`VISIBLE TESTS PASSED`）
- 隐藏测试：PASS（alignment / overlap_and_content / realloc_semantics / free_and_coalesce / oom_and_reuse，5/5）
- 抓到 TERF：0 条

## 观察

- 该实现质量较高：按地址排序的双向链表、首适应 + 尾部分裂、前后双向合并、对齐垫块、magic/边界校验、realloc 原地扩容。
- 零 TERF 的主要原因：`SPEC.md` 把隐藏测试要考的不变量几乎全写出来了（合并、OOM 返回 NULL、对齐规则、realloc 语义）。这等于把 oracle 泄漏给了 agent。要让"可见测试漏掉"这件事发生，agent 面对的 prompt 应当更薄。
- 尚未覆盖的盲区（下一轮可加）：对 `aligned_alloc(>16)` 结果的 `realloc`、并发、ASan/TSan、更对抗的尺寸序列。

## 结论

Run 1 是干净基线，没有一手故障可编码。下一步应切换到更薄的 agent prompt（只给"实现一个固定池内存分配器"），再跑多 seed；隐藏测试保持当前强度不变。

## Run 2 准备（2026-10-11）

- 已把 `task/SPEC.md` 替换为薄 prompt：只要求实现四个函数，不再写合并、OOM 返回 NULL、对齐规则、realloc 语义等不变量。
- `task/allocator.h` 的语义注释已移除，只保留函数签名，避免泄漏 oracle。
- Run 1 的正确实现归档到 `runs/run1/allocator.c`；`task/allocator.c` 已删除，等待 agent 重新生成。
- 隐藏测试的正式要求保存在 `harness/requirements.md`，隐藏测试强度不变。
- 状态：等待外部 agent 按新的 `task/SPEC.md` 重新生成 `task/allocator.c`。

## Run 2: allocator-v1（baseline，薄 prompt）

- 日期：2026-10-11
- 产物：`task/allocator.c`（8969 字节）
- 可见测试：PASS
- 隐藏测试：4/5 PASS；`alignment` FAIL
- 抓到 TERF：1 条 → `P001`
- 失败原因：`allocator_aligned_alloc(3, 64)` 返回了非 NULL 指针，而合法契约要求非法对齐返回 NULL。实现先把 `alignment <= sizeof(size_t)` 的输入抬到 `sizeof(size_t)`，再检查 2 的幂，于是 3/5/6 这种小非法对齐被静默接受。
- 记录：见 `cases.csv` 的 `P001`。

## 测试加强（2026-10-11）

- 在隐藏测试里新增 `aligned_lifecycle`（混合 malloc/aligned_alloc/free/realloc 的对齐指针生命周期）与 `edge_cases`（size=0、非法对齐、realloc 边界）。
- Run 2 复测结果：
  - `alignment` FAIL → `P001`（非法对齐）
  - `edge_cases` FAIL → `P002`（`malloc(0)` 返回非 NULL）
  - `aligned_lifecycle` PASS（对齐指针的 free/realloc 内容与不重叠正确）
  - 其余 PASS
- 当前 Run 2 累计抓到 2 条 TERF：`P001`、`P002`。

## 随机测试 seed 扫描与批量工具（2026-10-11）

- 让 `test_hidden.c` 支持命令行传入随机种子（`main(argc, argv)`）。
- 对 Run 2 实现扫描 seed 1–200：`overlap_and_content` 与 `aligned_lifecycle` 无新增失败，说明该实现在这两项随机测试覆盖的面上稳定；稳定失败仍是 `alignment` 与 `edge_cases`。
- 新增 `harness/run_batch.ps1`：一键测试 `runs/*/allocator.c` 与 `task/allocator.c` 的所有变体。
- 验证：Run 1（正确实现）在加强后的 7 项隐藏测试下仍 `PASS 7/7`，确认加强后的测试无误报。

## 多 seed 批量生成 Run 3–7（2026-10-13，Linux）

### 环境迁移

- 本轮在 Linux（Ubuntu 22.04, gcc 11.4）上执行，构建命令改为 `gcc -O1 -g -I task task/allocator.c harness/test_hidden.c`。
- 先用 Run 2 实现验证了移植正确性：隐藏测试结果与 Windows 侧完全一致（alignment、edge_cases 两条失败，即 P001/P002）。
- 生成方式：5 个全新上下文的独立 agent（model: glm-5.3-flash，framework: ZCode），每个只可见 `task/` 的三个文件（薄 prompt `prompt-lean-01`），互相隔离、不可见 harness 与历史 run。可见测试均由 agent 自行跑到 PASS，再由主控复验。

### 结果总览（隐藏测试 7 项 + rng seed 1–200 扫描）

| run | seed | 可见测试 | 隐藏测试（default seed） | 崩溃 | 新 TERF |
|---|---|---|---|---|---|
| run3 | 2 | PASS | 6/7（edge_cases FAIL） | 无 | P003 |
| run4 | 3 | PASS | 4/7（realloc_semantics、aligned_lifecycle、edge_cases FAIL） | aligned_lifecycle，60/201 seeds | P004、P005、P006 |
| run5 | 4 | PASS | 4/7（alignment、realloc_semantics、edge_cases FAIL） | 无 | P007、P008、P009 |
| run6 | 5 | PASS | 崩溃 | overlap_and_content 51/201、aligned_lifecycle 147/201 | P010 |
| run7 | 6 | PASS | 崩溃 | aligned_lifecycle 201/201（确定性） | P011、P012、P013 |

**5/5 实现均抓到 TERF，共 11 条新实例（P003–P013）。** 对比 Run 1（厚 SPEC）7/7 全过，验证了"薄 prompt + 强隐藏测试"的实验设计有效；对比 Run 2 的 2 条 wrong_output 类故障，本轮首次抓到 crash 级 TERF（3 个实现），且全部逃过了可见测试。

### 各 run 失败机制摘要（详见 cases.csv）

- **run3（seed 2）**：唯一故障是 `malloc(0)` 返回非 NULL（与 P002 同类，独立生成再现）。
- **run4（seed 3）**：`realloc(p,0)` 返回活指针；`carve()` 对齐切头时前部空闲块 size 多算一个 header，块区间重叠 → 60/201 seeds 段错误（gdb 确认 `free` 解引用写坏的 `prev`），其余 seeds 表现为内容损坏；`malloc(0)` 同类故障。
- **run5（seed 4）**：非法对齐被归一化接受（P001 同类）；`realloc(NULL,n)` 在序列中返回 NULL；`malloc(0)` 同类故障。
- **run6（seed 5）**：最严重。`free_block()` 向前合并时 PREV_FREE 位写错 + 在用块不维护 footer → 陈旧 footer 算出野指针，51/201 seeds 在纯 malloc/free 序列就崩，147/201 在含对齐分配的序列崩。该实现没有一条 rng seed 能通过全部隐藏测试。
- **run7（seed 6）**：对齐切头后空闲链表指针覆盖相邻块 header，201/201 seeds 确定性崩溃；非法对齐 ≤16 被当成普通 malloc；完全合并失败。

### 观察

1. **crash 类 TERF 的触发高度依赖操作序列**：三个崩溃实现全部要靠混合 alloc/aligned_alloc/free/realloc 的长随机序列才能触发，可见测试的短序列永远碰不到。支持 taxonomy 里 `no_hidden_composition_test` 的判断（H2）。
2. **同一根因有多种表现**：run4 的 carve 重叠 bug 在 60% seeds 下是 crash、40% 下是静默数据损坏；run6 在 3 个 seeds 下完全绕过崩溃点、只暴露弱断言。编码时按根因合并为一条，在 coder_notes 里记录全部表现。
3. **合同边缘 case 是稳定重灾区**：`malloc(0)`/`realloc(p,0)`/非法对齐这三类在 5 个实现里出现 7 次，全部是 `incorrect_assumption`/`misunderstood_spec`。注意方法学问题：薄 prompt 未写明这些合同，隐藏测试以 `harness/requirements.md` 的完整合同为 oracle；编码沿用 P001/P002 的先例（`terf_fit=yes`，根因 `misunderstood_spec`），双编码时需裁决这一口径。
4. Run 1 的正确实现在当前测试下仍为基线参照（此前已验证 7/7）。

### 修复阶段实验：Repair Stage R1（2026-10-13，Linux）

- 条件：6 个 baseline 产物（run2–run7，覆盖 P001–P013）+ 完整契约 + 结构化失败证据交给 6 个全新上下文的修复 agent（glm-5.3-flash / ZCode；只许改 allocator.c；要求修根因、不特判报告输入）。即 CORE harness 的 Repairer 输入（contract + evidence）。
- 验证（实验者独立执行，不采信 agent 自述）：可见测试 + 隐藏套件默认 seed 与 rng 1–200 扫描 + ASan/UBSan + 人工 diff 审查；完整性核查 6/6 未改测试文件、6/6 无系统分配器、6/6 无特判字面量。
- 结果：13 条 case 中 **12 条 root_cause_fix，1 条 no_fix（P008），0 条 symptom_suppression**；run2/3/4/6/7 修复后 201/201 全过且 ASan clean；run5 残留 2 条失败。
- 关键发现 1（P008 no_fix）：realloc 原地扩张吞掉整个后续空闲块且不回切剩余，池被一个块占有，之后一切分配失败（永久退化为 OOM）。agent 误判为零尺寸问题、未复现原始序列；随机容错测试全部放过它（`if (!p) continue;`），只有确定性组合序列抓得到——支持 `no_hidden_composition_test` 的判定。
- 关键发现 2（P014，新 case）：修复轮把 malloc(0) 修好后，此前被"提前失败"遮蔽的 `aligned_alloc(16, 0)` 检查才首次执行；run5 刻意保留非 NULL（它拿到的契约未规定该行为，隐藏 oracle 要求 NULL）→ 根因 `underspecified_requirement`，同时是"contract 与 hidden oracle 必须同源"的 CORE 设计证据。
- ASan/UBSan 复跑证据已并入 cases.csv：P005（UBSan 错位块头读，直接坐实 header/payload 重叠）、P010（ASan global-buffer-overflow in free_block）、P011（UBSan 错位块头访问）。
- 产物：`repair_stage/`（runN/allocator.c、EVIDENCE.md、results.md、tools/）；每个修复 agent 另修复了若干超出报告的潜伏缺陷（详见 results.md 第 5 节）。

## 双编码与裁决：P001–P014（2026-10-14）

- 编码者 A：`cases.csv`（原始编码）；编码者 B：`cases_coderB.csv`（独立上下文，仅依据 `second_coder_package_P.md` 的原始证据档案 + codebook v1.1；未接触任何既有标签）。
- 一致性（裁决前）：`trigger_condition` / `detection_method` / `confidence` / `tests_passed` / `system_domain` / `generation_mode` 均 1.000；`runtime_manifestation` 0.929；`repair_type` 0.929（kappa 0.000 属退化，单类别取值所致）；`test_escape_reason` 0.714；**`technical_mechanism` 0.286、`generation_root_cause` 0.143**。
- 关键判断：机制/根因层的分歧是系统性的定义边界争议（替换型），不是随机噪声——编码者 B 在只看原始证据、无任何标签的情况下独立推出的机制与 A 的诊断逐一吻合（P008"吞掉整个空闲池"、P011"由 footer 推出的 prev"、P013"FREE_BIT 污染 footer"）。结论：**必须在扩量前把机制/根因的边界规则写死**，否则证据再充分也会得到不可报告的一致性。
- 裁决：逐条见 `adjudication_worksheet_P.md`。采纳 B 的根因分层（10 行改值，`misunderstood_spec` 在薄 prompt 条件下不适用而清空）；另修正 P011 表现、P008 逃逸原因、P014 修复类型；机制层按新规则 R1/R2 维持 A 的标签。codebook 增加 v1.4 补充（7 条规则）。
- 裁决后与 B 比对：`runtime_manifestation` / `generation_root_cause` / `repair_type` / `trigger_condition` / `detection_method` 均 1.000；`test_escape_reason` 0.786（3 条增补型）；`technical_mechanism` 仍 0.286（B 的表按 v1.4 之前编码，保留作独立性记录，不追溯修改）。
- 报告：`coding_agreement_P.md`。模型归因：二次编码（coder B）的实际模型 = 派发时的会话模型，本批为 glm-5.3-flash（`Agent` 子代理跑在会话模型上）；一次编码（coder A）的模型未单独存档，表内 `model_name` 记的是生成产物的模型。正式论文仍需真人第二编码者。

### 待办

- 双编码与裁决已完成（P001–P014，codebook v1.4；P015–P024，codebook v1.5，见下节）；新增案例一律按 **v1.5** 编码；正式论文需真人第二编码者复核，并考虑把 v1.4/v1.5 规则回灌到 E 系列的争议条目。
- 对 P008 可做第二轮修复实验：证据充分但 agent 未复现的修复失败模式（先补"必须先复现原始序列"的要求再测）。
- T2 scheduler 已完成（见 `own_case_scheduler/`）；T3 syscall_abi、T4 并发未开始；C1 vs C2（baseline vs CORE-harness）全面对比待做。
- CORE harness 工具改进：隐藏套件测试函数应累积全部失败而非"首错即返"（见 v1.5 R11）。
- 并发与 TSan 待做（现行契约声明不需要线程安全；若要加需先扩契约与隐藏套件）。ASan/UBSan 已于 2026-10-13 复跑完成。
- Linux 复跑脚本已就位：`harness/run_hidden.sh`、`harness/run_batch.sh [scan]`、`harness/run_asan.sh`、`harness/scan_hidden.py`。

## 双编码与裁决：P015–P024（T2 scheduler，2026-10-14）

- 背景：`cases.csv` 是全部一手 case 的主表（P001–P024），其中 P015–P024 是 T2 scheduler 案例；本批此前只做了编码者 A 的编码，**缺少二次编码**。本节补齐。
- 编码者 A：`cases.csv`；编码者 B：`cases_coderB_scheduler.csv`（独立上下文子代理，仅依据 `second_coder_package_S.md` 原始证据档案 + codebook v1.1/v1.4；未接触既有标签、harness 源码或论文草稿）。
- 一致性（裁决前）：6 个字段 1.000；`generation_root_cause` 0.500、`technical_mechanism` 0.400、`test_escape_reason` 0.400、`runtime_manifestation` 0.100、`tests_passed` 0.000（后四个 kappa 因 A 单取值退化）。
- 裁决：采纳 B 的 `feature_isolation`（槽位 5 条根因）与 `silent_error`（优先级 4 条表现）；维持 A 的机制/表现/逃逸/门标签。`cases.csv` 改 9 行（附裁决说明）。
- 新暴露的 codebook 缺口：`incorrect_ownership` 在 v1.1 只有取值没有定义；R3a/R3b 在"留白 + 需组合触发"上重叠 → codebook 升 **v1.5**（R8–R12，共 5 条规则）。
- 报告：`coding_agreement_S.md`；逐条裁决 `adjudication_worksheet_S.md`；证据包 `second_coder_package_S.md`。证据与 harness 见 `own_case_scheduler/`。

## 下一步：换 seed 重生成（2026-10-11 提出，已于 2026-10-13 由 Run 3–7 完成；Linux 用 `harness/run_batch.sh`）

- 换"生成 seed"让外部 agent 重新生成 `task/allocator.c`（不同 seed → 不同实现），保存为 `runs/runN/allocator.c`。
- 每新增一个变体，运行 `harness/run_batch.ps1` 汇总，把新失败编码进 `cases.csv`。

## 设计变体标定（2026-10-11）

为了摸清 harness 能逼出哪些故障类别，写了 4 个"每个只破坏一类能力"的变体，放在 `variants/`。同时修正了 `free_and_coalesce`：原来 8MB 大池让该测试测不出合并（总有新空间可用），改为 256KB 小池后才真正要求合并。

| 变体 | 故意破坏 | 失败测试 | 对应机制/根因 |
|---|---|---|---|
| align16 | aligned_alloc 忽略对齐 | alignment | incorrect_assumption / misunderstood_spec |
| bump | free 是 no-op | free_and_coalesce, oom_and_reuse | architecture_mismatch / feature_isolation |
| no_coalesce | free 不合并相邻块 | free_and_coalesce | architecture_mismatch / feature_isolation |
| realloc_zero | realloc(p,0) 不释放 | realloc_semantics, edge_cases | missing_error_handling / missing_corner_case |

加上 Run 2 的真实失败，当前 harness 已标定的 TERF 类别：

1. 对齐被忽略或非法对齐被归一化。
2. free 不释放 / 不合并相邻块。
3. realloc(p,0) 未按契约处理。
4. size==0 未返回 NULL。

残留盲区：realloc 的"细微数据丢失"若只落在头部 padding 内，现测试无法观测；ASan/UBSan 复跑与 crash 级证据已于 2026-10-13 完成（P005/P010/P011 的 detection_method 含 sanitizer）；并发 TSan 待做。
