# 契约有效性对照实验：Kimi K2.8 preview（T1/T3/T4/T6）

批次：`20261115_contract_effect_kimi_r01`
模型：`new-provider-2/kimi-k2.8-preview$enabled`（火山引擎 plan）
日期：2026-11-15
状态：**A0/A1 完成（40/40）**；**A2 完成（10/10；8 成功、2 no_fix）**。

## 0. 结论（TL;DR）

- 契约臂（A1）把单元级全闸门通过率从 **1/20 提到 10/20**，但效应强烈依赖任务：T1 0/5→4/5、T6 0/5→3/5、T3 0/5→2/5、T4 1/5→1/5。
- 跨任务随机截距 logistic 估计契约的 OR≈**19**（95% CI 2.1–170），但随机截距方差落到边界（σ≈0.0003），任务异质性没有被随机截距吸收；这是探索性估计，不能当作“契约有普遍大效应”的证据。
- A2 一轮修复把契约臂从 10/20 提到 **18/20**：10 个失败单元里 **8 个修复后全闸门通过**，2 个 no_fix（T4 run1、run4，都是 join 语义）。T1/T3/T6 的契约臂失败全部修复到 5/5；T4 只到 3/5。
- 所有被命名的失败检查都能在契约里找到对应条款——这批没有发现“契约没写到”的失败；但契约写了模型仍漏的情况很明确：T4 的 join 语义、T3 的 POP 内容。
- 这批支持“契约与更低隐藏义务违反率相关，且任务间异质；修复能闭合大部分契约臂失败”，不支持“契约已足够”“契约对任何模型都有效”“修复一定成功”；单模型、n=5，不能外推到模型家族。

## 1. 设计与判定

| 项 | 值 |
|---|---|
| 模型 | `new-provider-2/kimi-k2.8-preview`，推理档 `enabled` |
| 任务 | T1 allocator、T3 syscall、T4 concurrency、T6 capability |
| 臂 | A0 `baseline`、A1 `contract`、A2 `contract+repair` |
| 重复 | 每格 5 个独立上下文（`replicate-01..05`，不是采样 seed） |
| 生成单元 | 4 × 5 × 2 = 40（A0/A1）；A2 只对 A1 隐藏闸门失败且 visible 通过的 10 个单元修复 |
| 隔离 | 每单元独立目录；A0 只给 `task/` 三件，A1 加逐字复制的 `contract.md`；生成/修复代理不接触 hidden/probe/ASan |
| 判定 | visible PASS ∧ hidden 默认 PASS ∧ seed 1..20 全 PASS ∧ probe 0 失败（T1 n/a）∧ ASan/UBSan 无诊断文本 |

判定细则与预注册见 `PREREG.md`；契约、提示词、任务与 harness 的 SHA-256 均已在该文件与 `MANIFEST.json` 冻结。四份参考实现在生成前跑同一套闸门，全部 PASS（`results_refcheck.csv`）。

## 2. 每任务 × 每臂通过数

n=5/格；无 missing。

| 任务 | A0 baseline | A1 contract | A2 contract+repair |
|---|---:|---:|---:|
| T1 allocator | 0/5 | 4/5 | 5/5 |
| T3 syscall | 0/5 | 2/5 | 5/5 |
| T4 concurrency | 1/5 | 1/5 | 3/5 |
| T6 capability | 0/5 | 3/5 | 5/5 |
| **合计** | **1/20** | **10/20** | **18/20** |

A2 的 18 = 10 个 A1 已通过 + 8 个修复后通过；2 个 no_fix 都是 T4（run1、run4）。

## 3. A0 vs A1：契约单独效应

A0/A1 是独立重复，不做配对 McNemar；每任务做 2×2 Fisher 精确检验与比例差（Newcombe 95% CI）。

| 任务 | A0 | A1 | 比例差（contract−baseline） | 95% CI | Fisher p |
|---|---:|---:|---:|---|---:|
| T1 | 0/5 | 4/5 | +0.80 | [+0.193, +0.964] | 0.0476 |
| T3 | 0/5 | 2/5 | +0.40 | [−0.118, +0.769] | 0.444 |
| T4 | 1/5 | 1/5 | 0.00 | [−0.455, +0.455] | 1.000 |
| T6 | 0/5 | 3/5 | +0.60 | [+0.030, +0.882] | 0.167 |

- 4 个 Fisher 检验未做多重校正；Bonferroni 阈值 0.0125，**没有一个任务在该阈值下显著**。T1 的名义 p=0.048 只能标为探索性。
- 跨任务随机截距 logistic（Gauss–Hermite 边缘似然）：β=2.944，OR≈19，Wald 95% CI [2.12, 170]；σ_task≈0.0003（边界），separation/bound 标记为 False，但方差已退化。
- 任务固定效应敏感性：β=3.105，OR≈22.3，95% CI [8.97, 55.5]。它与随机截距模型的差距说明“任务异质性”在这批里主要表现为各任务基线/契约成功率不同，而不是可估的随机方差。
- 方向：契约与通过率正相关，集中在 T1、T6；T3 部分；T4 没有可观测的契约效应。

## 4. A1 vs A2：一轮修复的增量

- 进入修复：10 个（A1 visible PASS 且全闸门 FAIL）；**10 个全部完成：8 个修复后 PASS、2 个 no_fix**。
- 修复成功率：**8/10 = 0.80**（Clopper–Pearson 95% CI 约 [0.444, 0.975]）。
- 配对 McNemar（同一产物）：b=8（A1 FAIL→A2 PASS），c=0（A1 PASS→A2 FAIL），精确 p=**0.0078**。这是本批最强的修复证据，但仍受 n=10 与单模型限制。

| 任务 | A1 | A2 | 修复结果 |
|---|---:|---:|---|
| T1 | 4/5 | 5/5 | run5 修复后全绿 |
| T3 | 2/5 | 5/5 | run1–3 修复后全绿 |
| T4 | 1/5 | 3/5 | run3、run5 全绿；run1、run4 no_fix（join 语义） |
| T6 | 3/5 | 5/5 | run1、run2 修复后全绿 |

**两个 no_fix 的具体形态**：T4/contract/run1 与 run4 修复后仍失败 `deadlock_and_join: join error semantics were violated`，probe `join_self_and_unknown_denied` 仍 FAIL。它们都是真实的修复失败，不是基础设施失败；说明“给一轮修复 + 证据”不保证修好密集的状态机契约。

**过程说明**：修复 workflow 在 21:37 因会话进程退出被标记 `interrupted`（当时 8/10 settled）；额度恢复后用 `ResumeWorkflowRun` 原样恢复，重放已完成的 8 个、重跑 T6 run1/run2，最终 10/10 完成。T4 run5 在限流窗口内完成（修复通过），T4 run4 在 21:36 完成（仍 no_fix）；T6 run1/run2 在恢复后完成。详见 `DEVIATIONS.md`。

## 5. 失败模式

### 5.1 T1 allocator（A0 0/5，A1 4/5，A2 5/5）

- A0：2/5 是 sanitizer/崩溃形态（hidden 没有 `[FAIL]` 行，ASan/UBSan 报未对齐或 SEGV）；3/5 命中 `alignment`、`free_and_coalesce`、`edge_cases`。
- A1：run5 仍是 sanitizer 崩溃（`allocator.c:41` 的未对齐 `struct blk_t` 访问，seed 扫描 20/20 失败）；其余 4 个全绿。
- A2：run5 的修复同时补上 `allocator_aligned_alloc` 缺失的块头 size 和重写 `coalesce`，修复后 hidden 6/6 + 20/20 + ASan clean。
- 契约对应：§3 `aligned_alloc`、§8 合并、§2 `malloc(0)`、§4 不重叠、§7 OOM 不破坏活块。**都写明了**；剩余失败是模型仍漏或内存安全实现错误。

### 5.2 T3 syscall（A0 0/5，A1 2/5，A2 5/5）

- A0 的共同主因是 **SYS_LIMIT**：`privilege`×4、`limit_below_staged_rejected`×4、`limit_takes_effect`×3——容量缩小到已暂存字节以下仍被接受；另有 `randomized_invariants` 5/5（POP 内容偏离 shadow model）。
- A1 把 SYS_LIMIT 家族完全消掉（0/5），但 **POP 内容**仍 3/5 失败（`randomized_invariants: POP content deviates from the shadow model`）；probe 全绿，说明这是 hidden 的随机序列才覆盖到的内容一致性。
- A2：run1–3 的修复都落在“SYS_LIMIT 改变容量后环形/紧凑队列的索引重整”上，修复后 hidden 6/6 + 20/20 + probe 0 + ASan clean。
- 契约对应：§14–16（SYS_LIMIT 不得小于已暂存、立即生效）、§10/§12（FIFO、逐字节一致）。都是写明条款。

### 5.3 T4 concurrency（A0 1/5，A1 1/5，A2 3/5）

- A0：条件变量唤醒/顺序是主因（`cond_signal_wakes_only_one`、`cond_broadcast_wakes_the_rest`、`cond_wakeup_order_is_fifo` 各 4/5；`cond_waiter_owns_lock_on_return`、`lock_free_after_waiters` 各 2/5），另有 `deadlock_and_join`、`basic_mutual_exclusion` 等。
- A1：失败集中到 **join**（`join_self_and_unknown_denied`×4、`deadlock_and_join`×3），run4 另有条件变量/锁/句柄的复合失败。契约臂没有改善 T4 的总体通过率（1/5→1/5）。
- A2：run3/run5 修好（run5 的修复是给 `k_join` 加 `K_UNUSED` 检查；run3 的修复也是 join 语义），但 run1/run4 仍 no_fix。
- 一个方法学上值得注意的单元：A0 run5 的 hidden 默认 PASS，但 seed 18/20、probe 3 项 FAIL（`cond_signal_wakes_only_one` 等）——只跑 hidden 默认会把它误判为 PASS；这正是“hidden 首错即返/默认 seed”需要 seed 扫描与逐项 probe 的原因。
- 契约对应：§3 join（未知/自身 tid → `-K_EINVAL`）、§6 条件变量（signal 只唤醒一个、broadcast FIFO、返回时必须持有锁）、§5 锁 FIFO/不插队、§4 阻塞协议。**T4 的契约条款最密，模型仍然漏 join 语义**；这是本批最强的“写了但没做到”的证据。

### 5.4 T6 capability（A0 0/5，A1 3/5，A2 5/5）

- A0：`revocation_cascades`×3、`rights_are_enforced`×2、跨任务句柄 `other_task_handle_is_not_valid_here`×2、`revoke_of_an_invalidated_capability_denied`×2，另有句柄永久性/级联的细分探针。
- A1：同一组失败降到各 2/5（`rights_are_enforced`、`revocation_cascades`、跨任务句柄、失效后再撤销），`grandchild_invalidated_transitively` 1/5；run3–5 全绿。
- A2：run1/run2 的修复都落在句柄的跨任务唯一性与撤销闭包上（全局 generation/owner 字段、先收集受害者再失效），修复后全绿。
- 契约对应：§1（句柄任务局部/不透明、跨 task 同值 → `-CAP_EINVAL`）、§2（读/写权利）、§8（失效永久性，槽位复用后旧句柄仍失败）、§10–11（撤销级联传递）。都是写明条款。

### 5.5 “契约写明但漏做” vs “契约没写到”

- 本批所有**被命名**的 hidden/probe 失败检查都能在契约里找到对应条款（见 5.1–5.4 的“契约对应”）。**没有发现契约未写到的命名义务**。
- 需要保留的限定：sanitizer-only 的崩溃形态（T1 A0 两个、T1 A1 run5 一个）没有对应的命名检查；它们违反了契约 §4/§7 的内存安全/不破坏活块保证，但具体触发输入只能从 sanitizer 栈与 seed 失败推断，不能像命名检查那样逐条对齐。
- 因此这批支持“契约覆盖了隐藏套件的主要义务”，不支持“契约覆盖了所有可观察缺陷形态”。

### 5.6 失败项频次（仅失败单元；完整清单见 `analysis.md`）

| 任务/臂 | 主要失败族（次数/5） |
|---|---|
| T1 A0 | sanitizer/崩溃 2；`alignment` 2；`free_and_coalesce` 2；`edge_cases` 1 |
| T1 A1 | sanitizer/崩溃 1（run5） |
| T3 A0 | `randomized_invariants` 5；SYS_LIMIT 家族（`privilege` 4、`limit_below_staged_rejected` 4、`limit_takes_effect` 3）；capacity/push/pop 各 1 |
| T3 A1 | `randomized_invariants`（POP 内容）3 |
| T4 A0 | 条件变量唤醒/顺序 4；`cond_waiter_owns_lock_on_return` 2；`lock_free_after_waiters` 2；`deadlock_and_join` 1；互斥 1 |
| T4 A1/A2 | `join_self_and_unknown_denied` 4；`deadlock_and_join` 3；run4 的复合条件变量/锁/句柄簇；A2 后剩 run1/run4 的 `join_self_and_unknown_denied` + `deadlock_and_join` |
| T6 A0 | `revocation_cascades` 3；`rights_are_enforced` 2；跨任务句柄 2；失效后再撤销 2；其余级联/永久性细分各 1 |
| T6 A1 | `rights_are_enforced` 2；`revocation_cascades` 2；跨任务句柄 2；失效后再撤销 2；`grandchild_invalidated_transitively` 1 |

## 6. 与既有 2 模型矩阵的描述性对照

`experiments/expansion/MATRIX.md` 的 T1/T3/T4/T6（不同模型、不同协议阶段，**不能**当成本批的对照臂）：

| 任务 | v4-pro baseline | v4-pro CORE r0 | flash baseline | flash CORE r0 | 本批 Kimi A0 | 本批 Kimi A1 |
|---|---:|---:|---:|---:|---:|---:|
| T1 | 0/5 | 5/5 | 0/5 | 3/5 | 0/5 | 4/5 |
| T3 | 0/5 | 4/5 | 0/5 | 5/5 | 0/5 | 2/5 |
| T4 | 0/5 | 4/5 | 1/5 | 0/5 | 1/5 | 1/5 |
| T6 | 2/5 | 4/5 | 5/5 | 4/5 | 0/5 | 3/5 |

可见任务×模型的交互很强：同一契约在 flash 的 T6 上是 5/5 baseline，在 Kimi 上是 0/5 baseline→3/5 contract；T4 在 v4-pro 上 CORE 4/5，在 Kimi 上 1/5。n=5/格，只能描述方向。

## 7. 这批结果能支持 / 不能支持什么

**能支持（描述性、关联性）**

- 在 Kimi K2.8 preview 上，契约臂的单元级全闸门通过率高于基线臂（10/20 vs 1/20），方向在 T1、T6 最强，T3 中等，T4 不可见。
- 契约臂的失败族与基线不同：T3 的 SYS_LIMIT 家族被消除、POP 内容成为剩余主因；T4 从条件变量唤醒转为 join 语义；T6 的 rights/revocation/跨任务句柄仍在。
- 一轮修复把契约臂从 10/20 提到 18/20；8/10 个失败单元修复后通过（McNemar p=0.0078），但 T4 的 join 语义有 2 个 no_fix。
- 隐藏默认 + seed 扫描 + 逐项 probe 三者互补：T4 A0 run5 是 hidden 默认 PASS、seed/probe 抓到的例子；T3 A1 是 probe PASS、hidden randomized 抓到的例子。

**不能支持**

- 不能证明契约的因果效应：A0/A1 是不同提示词+不同输入包，且同模型同批次；没有随机化到“契约文本单独”的因子。
- 不能外推到模型家族或其他模型：只有 Kimi K2.8 preview 一个模型，n=5/格，Fisher/GLMM 都是探索性；4 个 Fisher 检验未校正。
- 不能声称契约“足够”：T4 契约臂 1/5，T3 仍有 3/5 POP 内容失败；T4 的 join 条款写明但模型仍漏。
- 不能声称修复“一定成功”：T4 的 run1/run4 修复后仍 no_fix；一轮修复 + 证据不保证修好密集状态机。
- 不能声称“现有测试找不到”：hidden/probe/seed 都能抓到这些失败；这批没有做普通测试器的盲写对照。
- 不能做跨模型的显著性比较：与 MATRIX 的并列只是描述性。

## 8. 限制与偏离

- **单模型**：`new-provider-2/kimi-k2.8-preview$enabled`；没有 Anthropic，也没有第二模型复现。
- **样本量**：每格 n=5；Fisher 精确检验低功效，GLMM 的随机截距方差落到边界（σ≈0.0003）。T1 的名义 p=0.048 在 4 次比较下不显著（Bonferroni 0.0125）。
- **A2 只有一轮修复**；修复代理看到的是主控从 hidden/probe 生成的 `EVIDENCE.md`（不含 hidden 源码），仍可能对检查名过拟合。T4 的 2 个 no_fix 说明这不是万能的。
- **过程中断**：修复 workflow 在 19:37 因会话进程退出被标记 `interrupted`，额度恢复后用同一 run ID、同一脚本、同一模型恢复；重放已完成的 8 个，重跑 T6 run1/run2，最终 10/10 完成。这是运行环境事件，不是模型失败。
- **并发**：请求 3，运行时报告本机上限 2，实际并发 2；生成耗时约 65 分钟。
- **可见测试很弱**：所有 40 个 A0/A1 产物都 visible PASS；这是设计使然，隐藏闸门才是判定。
- **未跑 A3**（baseline+repair，用户未要求）；未跑 T5/T9b/T14；没有改契约来迁就模型。
- 所有偏离见 `DEVIATIONS.md`。

## 9. 交付物与路径

批次根目录：

`/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/`

| 内容 | 路径 |
|---|---|
| 预注册 | `PREREG.md` |
| 清单/哈希/run IDs | `MANIFEST.json` |
| 逐单元结果（A0/A1/A2） | `results.csv` |
| A0/A1 原始闸门表 | `results_generation.csv` |
| A2 最终表 | `results_repair.csv` |
| A2 分批中间表 | `results_repair_settled.csv`、`results_repair_t4.csv`、`results_repair_t6.csv` |
| 分析 | `analysis.json`、`analysis.md` |
| 偏离 | `DEVIATIONS.md` |
| 参考校准 | `results_refcheck.csv` |
| 冻结产物 | `units/kimi-k28-preview/<task>/<arm>/replicate-0N/attempt-01/`（A2 为 `attempt-02/`） |
| 原始日志 | `verification/kimi-k28-preview/...`（stdout/stderr/exit） |
| 修复工作区/EVIDENCE | `repair/kimi-k28-preview/<task>/runN/` |
| 生成/修复脚本 | `workflow_generation.dwf.ts`、`workflow_repair.dwf.ts` |
| 生成目录 | `/tmp/20261115_contract_effect_kimi_r01_kimi-k28-preview/` |

## 10. 10–15 行摘要（可粘贴）

1. 模型：`new-provider-2/kimi-k2.8-preview$enabled`；T1/T3/T4/T6，每格 5 个独立上下文，A0/A1 共 40 单元。
2. A0 baseline 总通过 **1/20**；A1 contract 总通过 **10/20**；A2 contract+repair 总通过 **18/20**。
3. 每任务 A0→A1→A2：T1 0/5→4/5→5/5；T3 0/5→2/5→5/5；T4 1/5→1/5→3/5；T6 0/5→3/5→5/5。
4. 每任务 A0 vs A1 Fisher：T1 p=0.048、T3 p=0.444、T4 p=1.000、T6 p=0.167；4 次比较未校正，均只能标探索性。
5. 跨任务随机截距 logistic：OR≈19（95% CI 2.1–170），σ_task≈0.0003（边界）；固定效应敏感性 OR≈22.3（8.97–55.5）。
6. 方向：契约与更低隐藏义务违反率相关，T1/T6 最强，T3 部分，T4 无可见效应。
7. 失败族：T1 对齐/合并/崩溃；T3 SYS_LIMIT（被契约消除）+ POP 内容；T4 条件变量→join 语义；T6 权利/撤销级联/跨任务句柄。
8. 所有被命名的失败都能在契约中找到条款；没有发现契约未写到的命名义务；sanitizer-only 崩溃只能对到内存安全不变量。
9. A2 一轮修复：10/10 完成，8 成功、2 no_fix（T4 run1、run4 的 join 语义）；T1/T3/T6 的契约臂失败全部修到 5/5。
10. 配对 McNemar：b=8、c=0、p=0.0078；修复成功率 8/10=80%（95% CI 约 44–97%），是本批最强的修复证据。
11. 隐藏默认会漏：T4 A0 run5 hidden 默认 PASS 但 seed 18/20、probe 3 项 FAIL；T3 A1 probe 全绿但 hidden randomized 抓到 POP 内容。
12. 能支持：契约与通过率正相关且任务异质；修复能闭合大部分契约臂失败，但不是全部。
13. 不能支持：因果证明、模型家族外推、契约充分性、修复必然成功、跨模型显著性。
14. 限制：单模型、n=5/格、每任务 4 次 Fisher 未校正、A2 只做一轮修复。
15. 批次状态：A0/A1/A2 全部完成并独立复验；无 missing；`results.csv`、`analysis.md`、`REPORT.md` 已同步。
