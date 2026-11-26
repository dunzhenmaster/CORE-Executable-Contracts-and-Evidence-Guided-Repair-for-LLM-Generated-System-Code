# REPORT — 20261116_contract_effect_mm_r01

**模型：MiniMax-M3.1-Flash（app modelKey `mmodel`）｜任务：T1 / T3 / T4 / T6｜每格 5 个独立上下文**
**单模型复现，不能外推到模型家族。**

---

## 1. 批次身份与执行口径

| 项 | 值 |
|---|---|
| 批次 ID | `20261116_contract_effect_mm_r01` |
| 被测模型 | MiniMax-M3.1-Flash（子会话继承会话模型；预检烟测子会话自报同一模型） |
| 调度方式 | `create_chat_session`（agentic-session），每单元一个新会话/新上下文，无复用 |
| 隔离等级 | **弱**（与原 ZCode 批次同档：被测模型在宿主文件系统中运行，隔离靠提示词约束而非沙箱） |
| 提示词 | `rq6/prompts/{baseline,core,repair}.md` 逐字使用，仅替换 {DIR}/{HDR}/{IMPL} |
| 契约 | T1 `experiments/expansion/contracts/allocator.md`、T3 `rq6/contracts/syscall.md`、T4 `rq6/contracts/kernel.md`、T6 `rq6/contracts/capability.md`，逐字复制未改一字 |
| 闸门（主控复跑） | visible（exit 0 + `VISIBLE TESTS PASSED`）、hidden 默认种子（`ALL HIDDEN TESTS PASSED`）、seed 1..20 全过、probe 0 FAIL/SKIP（T1 n/a）、ASan/UBSan 无诊断文本 |
| 超时 | visible/hidden 120s、每 seed 60s、probe/ASan 120s（见 DEVIATIONS D5） |
| 闸门自检 | 参考实现 4/4 全过（`results_refcheck.csv`），说明闸门本身无缺陷 |
| 缺失 | 0 个 `missing`；1 次基础设施失败已按策略重试一次（DEVIATIONS D6） |

被测模型的自报结果一律不作数：每个单元都由主控独立编译、复跑全部闸门后判定。

**上下文独立性与模型身份的审计证据**：44 个单元目录逐一对应 **44 个互不相同的宿主会话**（无复用），
每个单元的 `dispatch.json` 记录了 `session_id`、`dispatched_at_utc`、`completed_at_utc`、`model_resolved`
与隔离档。其中 8 个 T3 单元与 `T1/contract/run2` 的派发记录在生成时漏写，已按宿主逐会话 transcript
（含单元工作目录路径）精确复原并补录，详见 DEVIATIONS D7——属记录层补录，未触碰实现、契约、测试或闸门判定。

---

## 2. 主结果（每任务 × 每臂，PASS/有效单元）

| 任务 | A0 baseline | A1 contract | A2 contract+repair |
|---|---:|---:|---:|
| T1 allocator | 0/5 | **5/5** | 5/5 |
| T3 syscall | 0/5 | **5/5** | 5/5 |
| T4 concurrency | 0/5 | **3/5** | 4/5 |
| T6 capability | 4/5 | 3/5 | **5/5** |
| 合计 | 4/20 | 16/20 | 19/20 |

- A1 的提升集中在 T1/T3（0/5 → 5/5）与 T4（0/5 → 3/5）。
- **T6 是反例**：contract 臂 3/5 低于 baseline 臂 4/5；A2 修复后回到 5/5。该反例说明"契约先行"不是逐任务单调增益。
- A2 只对 A1 全闸门失败且 visible 通过的 4 个单元开放（T4/r1、T4/r3、T6/r2、T6/r4），其余 16 个 A1 单元记 `not_needed`（产物与 A1 同一 sha256）。

## 3. A0 vs A1（独立重复；每任务单独 Fisher 精确检验 + Wilson/Newcombe 95% CI）

| 任务 | baseline | contract | 比例差 | 95% CI | Fisher p |
|---|---:|---:|---:|---|---:|
| T1 | 0/5 | 5/5 | +1.000 | [+0.386, +1.000] | 0.0079 |
| T3 | 0/5 | 5/5 | +1.000 | [+0.386, +1.000] | 0.0079 |
| T4 | 0/5 | 3/5 | +0.600 | [+0.030, +0.882] | 0.167 |
| T6 | 4/5 | 3/5 | −0.200 | [−0.604, +0.310] | 1.00 |

跨任务随机截距 logistic（Gauss–Hermite 边缘似然，logit p = α + β·arm + u_task）：

- β(contract) = 2.880，**OR = 17.8**，Wald 95% CI [3.2, 99.3]，σ_task = 0.608，未触分离/边界；
- 任务固定效应敏感性分析：β = 3.351，OR = 28.5，95% CI [8.78, 92.8]。

**解读（措辞限定）**：在本批次的 4 任务 × 5 上下文上，给出契约与 A0 相比，与更高的全闸门通过率**相关**
（跨任务合并 OR 约 18–29，区间很宽）。这只是"支持/估计"，不是"证明"：
- 每格 n=5，Fisher 检验的分辨力有限，T4 的 p=0.167、T6 的 p=1.00；
- 任务数只有 4，且 T6 方向相反，合并估计主要由 T1/T3 两个任务驱动；
- p 值未做多重比较校正，按探索性、未校正报告。

## 4. A1 vs A2（同一产物配对）

- 进入修复 4 个；修复后全闸门通过 3 个（成功率 0.75）；
- b (A1 fail → A2 pass) = 3，c (A1 pass → A2 fail) = 0；**精确 McNemar p = 0.25**（未校正，探索性）；
- 未修复成功：T4/replicate-01（残留 `randomized_invariants`）。

单轮修复在本批次的方向上与 A1 一致（b>c，无回归），但样本仅 4，统计上不足以支持强结论。

---

## 5. 失败族（仅失败单元；契约覆盖情况按契约文本判定）

| 任务 | 臂 | 主要失败检查 | 契约是否写明 |
|---|---|---|---|
| T1 | A0 | `edge_cases`×5、`alignment`×2 | 写明（契约 §2/§3 明确 malloc/aligned_alloc 的对齐与无效参数规则，并声明"可见套件很弱，隐藏套件用不同尺寸/对齐"） |
| T3 | A0 | `limit_below_staged_rejected`×5、`privilege`×4、`randomized_invariants`×4 | 写明（§15 limit 下界、§14 特权门控；随机不变量是对上述条款的随机化实例化） |
| T4 | A0 | `condvar_wait_signal`×5、`randomized_invariants`×4、`condvar_broadcast_and_order`×2、`cond_signal_wakes_only_one`×2、`cond_broadcast_wakes_the_rest`×2、`cond_wakeup_order_is_fifo`×2、`cond_waiter_owns_lock_on_return`×1、`lock_free_after_waiters`×1 | 写明（契约 §9/§10/§11/§12 的等待—唤醒—持锁语义） |
| T4 | A1 | `deadlock_and_join`×2、`join_self_and_unknown_denied`×2、`randomized_invariants`×1 | 写明（§3 `k_join` 的未知 tid/自 join → `-K_EINVAL`；§27 退出必须唤醒 join 者） |
| T4 | A2 | `randomized_invariants`×1 | 写明（残留） |
| T6 | A0 | `basic_ownership_and_io`、`revocation_cascades`、`blob_create_bad_task_denied`、`blob_create_zero_size_denied`、`blob_create_oversize_denied`、`blob_create_with_full_cap_table_denied`、`grandchild_invalidated_transitively` 各 ×1 | 写明（契约 §7/§8/§10/§11 的所有权、级联撤销、失效永久性） |
| T6 | A1 | `destroy_invalidates_handles`×1、`destroyed_handles_other_task_still_invalid_after_reuse`×1、`destroyed_handle_cannot_be_granted_after_reuse`×1 | 写明（§7 销毁后所有任务中的能力全部失效；§8 失效永久性） |

**"契约写明但模型仍漏"**：本批次观察到的全部失败族都能在契约文本里找到对应条款——
没有出现"契约未覆盖"的新失败族。这意味着这批失败不是契约缺口造成的，但**不能据此认为契约已完备**：
契约文本本身存在已知歧义（见 §6 T4 盲写测试器的参考实现失败项）。
另有一处**契约未规定**的场景在 T6 出现：`blob` 槽位选择顺序、能力表替换顺序、blob 初始字节内容均"不规定"，
模型必须写出一种实现，隐藏套件与探针不依赖具体顺序——这类自由度不是失败原因，但会影响产物间的可比较性。

## 6. 二次审查（独立仪器；**单独报告，不并入 PASS/FAIL 判定**）

1. **T1 密封 18 项审查**（`experiments/exp_c/audit/audit.c`，sha256 `fd53ae5a…f98140`，与登记值一致）：
   A0 5 个产物 14–15/18 通过（3–4 项失败）；A1 5 个产物 4 个 18/18、1 个 17/18。
   → A1 在独立仪器上同样占优，且抓到一个隐藏套件放过的产物（T1/contract/replicate-05）。
2. **T4 独立状态化模型测试器**（`experiments/exp_a/t4_stateful.py`，200 场景/产物）：
   A0 5/5 产物 200/200 场景全部违例；A1 中 3/5 产物 0 违例，
   T4/contract/replicate-01 在 seed 22 违例（"lock 0: handoff owner 1, contract requires 3"），
   其 A2 修复产物在同一 seed 仍违例——**该产物虽通过隐藏套件，但独立状态化测试器认为它违反契约的锁交接 FIFO**。
3. **盲写普通测试器**（`experiments/exp_blind/{t4,t6}/blind_test.c`，只见过 contract.md + 头文件 + SPEC.md）：
   - T4：A1 与 A2 产物失败的检查均为 `join_exited_immediate`、`signal_waiter_ready`、`signal_waiter_retried`，
     这三项**参考实现本身也失败**（`experiments/exp_blind/results_blind.md` 已记录为"契约文本/实现惯例不一致"的已知噪声），
     因此不计为产物故障；`T4/contract/replicate-01` 与其修复产物额外失败 `yield_*` 三项，
     与状态化测试器的发现方向一致。
   - T6：A0/replicate-01 失败 5 项；A1 中 replicate-02 在盲写测试器下**挂起**（5 个 seed 全部超时，与其 hidden 挂起同源），
     replicate-03 失败 `blob_create_validation`、`rights_and_grant_validation`（隐藏套件未捕获），replicate-04 失败 5 项（含 `permanence_after_destroy`）。
     两个 A2 修复产物在盲写测试器下均通过。

**结论**：二次审查与主闸门总体同向，但暴露出主闸门的盲区——至少 T4/contract/replicate-01、
T6/contract/replicate-03 两处是"隐藏套件放行、独立仪器不认可"的产物。

## 7. 事后泄漏检查（弱隔离档的必需项）

对全部 44 个被测产物源码做标记/检查名/源码片段三路扫描（`leakage_check.py`，`leakage_check.json`）：

- 扫描 44 个产物；命中 **0**；
- 探针词表：198 个隐藏/探针检查名 + 文件名标记（`test_hidden`、`probe_edges`、`ALL HIDDEN TESTS` 等）+ 隐藏/探针源码片段。

**这只能说明产物里没有留下"读过隐藏材料"的痕迹，不能排除被测模型在运行中读取过宿主上的其他文件。**
弱隔离档的残余风险不能被排除，必须写进限制。

**目录卫生核查**：冻结后的 `units/` 目录内可执行文件数为 0（协议 §8 达成）；生成目录 `/tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/`
下 40 个单元目录各留有一个被测模型自建的 `visible` 二进制（由 `task/test_visible.c` 编译），主控的 hidden/probe/ASan 二进制
一律构建于 `/tmp/ce_*` 并在闸门后删除，从未写入生成目录。闸门只从源码重新编译运行，不使用这些二进制，口径不受影响
（详见 DEVIATIONS D3 的核查更正）。

## 8. 与既有数据的定性对照

| 任务 | flash baseline / CORE r0 | v4-pro baseline / CORE r0 | **MiniMax A0 / A1 / A2** | Kimi-K2.8 A0 / A1 / A2 |
|---|---|---|---|---|
| T1 allocator | — | 0/5 → 5/5 | **0/5 → 5/5 → 5/5** | 0/5 → 4/5 → 5/5 |
| T3 syscall | 0/5 → 5/5 | 0/5 → 4/5 | **0/5 → 5/5 → 5/5** | 0/5 → 2/5 → 5/5 |
| T4 concurrency | 1/5 → 0/5 | 0/5 → 4/5 | **0/5 → 3/5 → 4/5** | 1/5 → 1/5 → 3/5 |
| T6 capability | 5/5 → 4/5 | 2/5 → 4/5 | **4/5 → 3/5 → 5/5** | 0/5 → 3/5 → 5/5 |
| 7 任务合计 | — | baseline 10/35 → CORE r0 31/35 → final 35/35 | 本批次 4 任务：4/20 → 16/20 → 19/20 | 4/20 → 10/20 → 18/20 |

（Kimi 列为 `20261115_contract_effect_kimi_r01`，同一协议、同一契约与提示词，唯一差别是闸门超时更严
（visible/hidden 60s、每 seed 20s），见 DEVIATIONS D5。）

**定性对照**：
- 三个模型在 T1/T3 上都呈现"契约臂远好于 baseline"；在 T4 上都明显更难（契约臂仍会挂或违反 join 语义）。
- T6 的模型×任务交互很强：flash 5/5→4/5、v4-pro 2/5→4/5、Kimi 0/5→3/5、MiniMax 4/5→3/5。
  **契约先行不是逐任务单调增益**——这与既有批次一致，是本批次最重要的负向证据之一。
- 修复（A2）在 Kimi（10→8 修好）与本批次（4→3 修好）上都表现为"只把失败变成通过、不产生回归"（b>c，c=0）。
- 与 P0-1（r0 10/32 → rc 25/32）同向：契约+修复的累计效应远大于契约单独效应。

## 9. 限制（必读）

1. **单模型**：只有 MiniMax-M3.1-Flash 一个模型；所有结论不能外推到模型家族。跨模型对照只是并列描述。
2. **样本小**：4 任务 × 每格 5 个上下文；单任务 Fisher 检验分辨力低，T4/T6 的 p 值不显著；跨任务合并估计由少数任务驱动。
3. **弱隔离**：被测模型运行在宿主文件系统，只有提示词约束。事后泄漏扫描 0 命中不等于不存在污染。
4. **单轮修复**：A2 只跑一轮，未观察"多轮修复"的边际收益；A2 进入队列仅 4 个单元，配对统计功效很低。
5. **任务选择**：只跑 T1/T3/T4/T6（T5/T9b/T14 未跑），T4 本身存在已知的契约歧义（参考实现也不满足盲写测试器的若干检查）。
6. **超时口径差异**：与 Kimi 批次不同（120s/60s vs 60s/20s），跨批次对照时需留意"挂起"判定可能不同。
7. **未做**：A3（baseline+repair）按协议默认不加；T6 专用 16 项盲写测试未新写（复用了 `experiments/exp_blind` 的既有盲写器）。
8. **p 值未校正**，一律按探索性读取；措辞使用"支持/估计/关联"，不使用"证明"。
9. **记录层补录**：8 个 T3 单元与 1 个 T1 单元的派发记录在生成时漏写，事后按宿主 transcript 复原（DEVIATIONS D7）。
   复原依赖 transcript 中的工作目录路径，映射唯一且与产物哈希一一对应；但严格说这批单元的**派发时刻**是按会话活动窗口反推的，
   而非当时的实时记录。测量数值不受影响。

## 10. 产物清单

批次目录：`experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/`

| 文件 | 内容 |
|---|---|
| `PREREG.md` | 生成前预登记（提示词/契约/任务输入/闸门 sha256、单元矩阵、停止规则） |
| `MANIFEST.json`、`units_matrix.json` | 批次清单与 40 单元矩阵 |
| `dispatch_log.jsonl` | 每单元的会话 ID、模型、隔离档、时间戳（含基础设施失败与重试） |
| `units/minimax-m3.1-flash/<task>/<arm>/replicate-0N/attempt-0X/` | 冻结产物（task/ 三件套、契约、EVIDENCE.md、PROMPT.md、dispatch.json、实现源码） |
| `verification/` | 每闸门每种子的原始 stdout/stderr/exit 日志；`refcheck/` 参考实现自检 |
| `verification/secondary_audits/` | 二次审查原始输出（密封 18 项、状态化 200 场景、盲写测试器） |
| `repair/` | A2 工作目录（含 EVIDENCE.md 与修复产物） |
| `results_generation.csv`、`results_repair.csv`、`results.csv` | 闸门结果与合并结果 |
| `results_refcheck.csv` | 闸门自检（4/4 PASS） |
| `analysis.json`、`analysis.md`、`pairs.csv`、`units.tsv`、`state.tsv` | 统计与表格 |
| `leakage_check.json` | 事后泄漏检查 |
| `DEVIATIONS.md` | D1–D7 偏离与补录记录 |

生成阶段原始目录（被测模型实际写入处）：
`/tmp/20261116_contract_effect_mm_r01_minimax-m3.1-flash/<task>/<arm>/run<N>/`
