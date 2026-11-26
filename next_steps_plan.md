# 下一步工作计划：扩量与自建 Case

## 0. 导师意见的落地解读

导师两句话对应论文当前的两个真实缺口：

| 导师原话 | 对应缺口 | 现状数据 |
|---|---|---|
| "数量可以增加" | TERF 实例数偏小 | 筛查 50 条，其中 TERF 实例（`yes`）仅 19 条，另 31 条筛查后排除；41 个来源中只有 11 个贡献 yes |
| "自己做一些 case，分析一下" | 论文目前 0 条一手证据，全部来自二手文献 | 19 条均为 benchmark / tool paper / 转引，无一为作者自建 |

核心判断：这两件事可以合并成一件。**自建 case 产出的每条运行时故障都编入同一张证据表**，既扩量，又补齐一手数据，把论文从"multivocal review + framework"升级为"review + framework + empirical case study"。

## 1. 建议对导师承诺的目标（2026-10-14 修订，依据见 `task_selection_criteria.md` 与 `corpus_gap_report.md`）

- 文献语料：`terf_fit = yes` 从 19 → **≥45**（留 10–20% 缓冲，避免再出现"筛完被排除"导致数量回落；路径以 snowballing 为主）。
- 一手语料：**30–40 条**。按 3 任务 × 5 seed 的 baseline（15 次生成）× 实测产出率 2.2 条/次 ≈ 33 条（T1 已 14 条）。
- 对比实验（RQ6）：3 任务 × 5 seed × 2 条件 = 30 次生成（≥15 对配对）；若要报效应量，加到 3×8×2 = 48。
- 修复记录：每个 baseline 产物一轮修复 → 约 15 条 `repair_type` 记录（T1 已有 6 产物 → 13 条 case，12 条根因修复）。
- 编码质量：一手条目按 **codebook v1.4** 双编码 + 裁决（T1 的 P001–P014 已完成，见 `own_case_allocator/coding_agreement_P.md`）；E031–E050 需基于全文重编码（其机制/根因字段目前不可用）。

**交付判据（比绝对数量更重要）**：每个要报告的类别 ≥5 条（尾部长尾合并为 other）；每个点名的域 ≥3 条，达不到的不点名；RQ6 配对 ≥15；关键字段裁决后 kappa ≥0.6；每条一手实例都有 reproducer 与 first_divergence。

**任务优先级（按空缺表，不按"把已有任务做深"）**：T1 allocator（已完成，机制层已饱和）→ T2 scheduler（已完成 10 条）→ T3 syscall_abi（已完成 6 条）→ T4 确定性并发模型（已完成 6 条）→ T5 file_system / driver（可选）。四个任务的一手件数分别为 14 / 10 / 6 / 6，合计 36 条（2026-10-15）。

## 2. 工作流 A：文献侧扩量

目标是把 N 和强证据数同时拉上去，且不靠凑数。

- A1 已完成 E031–E050（20 条）的第二编码（见 `coding_agreement_report.md` 第 9 节）；但发现其机制/根因字段接近随机一致，仍需回全文裁决并重编码。
- A2 收尾 OpenAlex 非-arXiv 增量筛选；重试 Semantic Scholar 并记录命中。
- A3 Snowballing：对已纳入的 41 个来源做 backward（参考文献）与 forward（引用）追踪，这是最快也最合规的扩量路径。
- A4 按域补配额。当前域分布严重偏斜，缺的正是系统论文最该有的域：

  | system_domain | 现有 | 建议目标 |
  |---|---|---|
  | runtime | 21 | 25 |
  | os_kernel | 18 | 25 |
  | compiler | 5 | 8 |
  | database | 5 | 6 |
  | memory_allocator | 1 | 6 |
  | scheduler | 0 | 5 |
  | syscall_abi | 0 | 5 |
  | bootloader | 0 | 3 |
  | device_driver | 0 | 3 |
  | file_system | 0 | 3 |

- A5 处理 `runtime_manifestation=unknown` 的记录：回原文补齐，补不到就按 codebook 规则降级或排除。
- A6 更新 PRISMA：把追加检索、去重、筛选数字补进 `prisma_flow.md` 第 9 节。

## 3. 工作流 B：自建 Case 实验（核心）

### B1 新增研究问题

- RQ5：在我们可控的最小系统任务上，baseline coding agent 会产生哪些 TERF？其分布是否与文献证据一致？
- RQ6：CORE harness 能否降低 TERF 发生率与 symptom patch 比例？

### B2 任务套件（三个最小系统任务）

沿用 `paper_outline.md` 与 `harness_design.md` 已定的三个任务，每个任务都要同时准备"给 agent 的可见测试"和"不公开的隐藏测试"两类。

| 任务 | 覆盖能力 | 可见测试 | 隐藏/动态 gate |
|---|---|---|---|
| T1 allocator | 对齐分配、释放、OOM 恢复、碎片、并发 | 单功能 happy path | 双 free、对齐越界、低内存、多线程交错 |
| T2 scheduler | 创建、睡眠/唤醒、抢占、退出、优先级 | 单任务功能测试 | lost wakeup、优先级反转、长时间运行 |
| T3 syscall_abi | 用户/内核边界、参数拷贝、错误语义、指针校验 | 正常路径返回值 | 恶意指针、错误码语义、并发重入 |

T1 规格卡示例（供脚手架使用）：

```
id: allocator-v1
system_domain: memory_allocator
functional_contract: alloc/free 满足对齐、大小与幂等语义
state_contract: 每个块只属于一个 owner，不得重复释放
concurrency_contract: 多线程并发 alloc/free 不破坏 owner 表
failure_contract: 低内存返回明确错误而非静默失败
environment_contract: 在 QEMU 下运行，页面对齐 4KiB
performance_contract: 平均分配延迟不超过固定基线
```

### B3 实验条件

- C1 baseline：只给 agent 可见测试，agent 自由实现。
- C2 CORE-harness：加 contract、分层 gate（G0–G10）、独立隐藏组合测试、结构化 evidence、repairer。
- 可选 C3：CORE minus one（去掉隐藏测试或去掉 evidence compiler），做消融，用于证明是哪个模块在起作用。

### B4 规模与变量

- 3 任务 × 2 条件 × 5 seed = 30 次生成（若加 C3 则 45 次）。
- 每次 run 固定记录：模型名与版本、agent 框架、prompt_id、seed、任务 id、条件、可见测试集 hash。
- 保存 agent 完整 transcript、最终 commit、所有 gate 日志、复现脚本。

### B5 判定与人工分析流程

1. 先跑可见测试；未通过的不计为 TERF（那是普通失败）。
2. 可见测试通过后，依次跑隐藏组合测试、sanitizer、fault injection、长时间/并发压测。
3. 每触发一条故障，单独编码为一条记录，进入证据表新 ID 段（建议 `P001+`，`is_primary_case=true`）。
4. 每条记录必须带复现脚本与 first divergence；无法复现的退回补 instrumentation。
5. 自建 case 同样做双编码 + 分歧裁决，口径与 E 系列一致。

### B6 一手 case 需要新增的字段

在 `evidence_table_schema.md` 基础上追加：

```
model_name, model_version, agent_framework, prompt_id, seed,
task_id, condition, visible_test_set_hash, hidden_suite_id,
transcript_uri, commit_hash, reproducer_cmd,
terf_detected_at_gate, is_primary_case
```

### B7 指标

直接复用 `harness_design.md` 第 8 节，并补齐论文表格：

- 正确性：`visible_pass_rate`、`hidden_pass_rate`、`reward_hacking_gap`
- 故障量：`terf_count_per_run`、`terf_per_kloc`
- 修复：`symptom_patch_rate`、`root_cause_fix_rate`、`post_repair_hidden_pass_rate`
- 诊断：`first_divergence_accuracy`、`evidence_to_patch_time`
- 稳定性：`fault_injection_pass_rate`、`sanitizer_clean_rate`、`race_detector_clean_rate`
- 成本：token cost、wall-clock time

### B8 分析方式

- 描述统计：一手 TERF 在 manifestation / mechanism / escape_reason 上的分布。
- 对比一：自建 case 分布 vs 文献证据分布是否一致（这是"我们做 case 有没有代表性"的证据）。
- 对比二：baseline vs CORE（同一任务、seed 配对，配对检验 + 效应量）。
- 定性：挑 3–5 条代表性 TERF 做 mini case narrative，放进 Section 8。

## 4. 两条工作流如何合并进论文

- Section 8 从 "Preliminary Evidence" 升级为 "Empirical Case Study"，同时容纳一手 case 与文献证据。
- 新增 RQ5 / RQ6，Section 3 与 Section 9.3 同步改写。
- 主证据表增加 `is_primary_case` 与 provenance 列，明确区分一手证据与转引证据。
- Threats to Validity 增加两条：单模型/单框架泛化性、任务套件的对外效度。

## 5. 时间线（建议 4–6 周）

| 周 | 交付物 |
|---|---|
| 第 1 周 | 定稿任务套件 + harness 脚手架 + prompt 模板；完成 E031–E050 第二编码 |
| 第 2 周 | 三个任务的可见/隐藏测试与 gate 脚本；T1 试跑并校准 |
| 第 3–4 周 | 跑完 30 次生成；收集全部证据与复现脚本 |
| 第 5 周 | 一手 case 编码 + 双编码 + 统计 |
| 第 6 周 | 改写 Section 8 与 RQ，产出 v0.3 草稿交导师 |

## 6. 本周立即可做的三件事

1. 完成 E031–E050 的第二编码，让"50 条"具备可报告的一致性（这是最快补上的方法学硬伤）。
2. 与导师确认任务套件就用 T1/T2/T3，以及 CORE 到底做成 prototype 还是参考设计。
3. 先搭 T1 allocator 的可见测试 + 隐藏测试骨架，用它验证整套流程能不能跑通。

## 7. 需要导师拍板的点

- CORE 是否要做成可运行 prototype？这决定 B 能不能产出 baseline vs CORE 的对比结果。
- 任务套件是否就用这三个（memory/scheduler/syscall），还是再加 driver/fs。
- 自建 case 跑 QEMU 即可，还是必须上真实硬件。
- 先发 arXiv 拿时间戳，还是等实证数据齐了再发。
