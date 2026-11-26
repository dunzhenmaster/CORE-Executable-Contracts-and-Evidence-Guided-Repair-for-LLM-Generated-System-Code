# 契约先行效应实验报告 — Qwen4-Max（批次 20261116_contract_effect_qwen4_r01）

## 0. 结论速览

- 模型：**Qwen4-Max**（app modelKey `qmodel_latest`，reasoningEffort=null → 目录默认 high）。每个单元都是该模型的全新独立上下文；身份证据为宿主侧 transcript 的 `runtime-config` 记录（46/46 会话均为 `qmodel_latest`），不依赖被测模型自报。
- 设计：4 任务 × 2 臂（A0 baseline / A1 contract）× 5 个独立上下文 = 40 生成单元；A2 = 对 A1 闸门失败单元做单轮行为级证据修复（6 个）。**run1..run5 是独立上下文编号，不是随机种子。**
- 全闸门通过率（visible + hidden 默认 + seeds 1..20 + probe + ASan/UBSan 全过）：

  | 任务 | 套件 | A0 baseline | A1 contract | A2 contract+repair |
  |---|---|---|---|---|
  | T1 | allocator | 0/5 | 2/5 | 4/5 |
  | T3 | syscall | 1/5 | 5/5 | 5/5 |
  | T4 | concurrency | 0/5 | 2/5 | 5/5 |
  | T6 | capability | 5/5 | 5/5 | 5/5 |
  | 合计（描述性） | | 6/20 | 14/20 | 19/20 |

- 契约效应（A0→A1，非配对）：描述性 +8/20；逐任务 Fisher 仅 T3 名义显著（p=0.0476），T1/T4 p=0.4444（不显著），T6 天花板。
- 修复效应（A1→A2，配对）：6 个可修复单元中 5 个 FAIL→PASS、0 个 PASS→FAIL；精确 McNemar 双侧 p=0.0625（单侧 0.0312）。

## 1. 方法

### 1.1 臂与提示
- A0 baseline：仅 SPEC.md + 头文件 + test_visible.c 三件，逐字模板 `rq6/prompts/baseline.md`。
- A1 contract：在三件之外加 `contract.md`（权威规格），逐字模板 `rq6/prompts/core.md`（"契约先行"）。
- A2 contract+repair：A1 失败产物 + 契约 + 三件 + `EVIDENCE.md`，逐字模板 `rq6/prompts/repair.md`。
- 提示一致性：`check_prompts.py` 比对每个会话首条用户消息（剥离宿主 wrapper）与单元 PROMPT.md，**46/46 逐字一致，0 偏差**。

### 1.2 闸门（控制器独立运行，被测模型看不到隐藏/probe/ASan 源码或输出）
- visible：`gcc -std=c11 -O1 -g`，exit 0 且含 `VISIBLE TESTS PASSED`。
- hidden 默认：含 `ALL HIDDEN TESTS PASSED`。
- seeds 1..20：同一隐藏二进制逐种子运行，20/20 通过（124=hang，139/负=crash）。
- probe：`probe_edges.c`，0 个 FAIL/SKIP（T1 无 probe，记 n/a）。
- ASan/UBSan：`-fsanitize=address,undefined -fno-sanitize-recover=all`，**以诊断文本判定**（AddressSanitizer / runtime error: / UndefinedBehaviorSanitizer）；隐藏断言非零退出但无 sanitizer 诊断记 hidden_fail，不算 sanitizer 失败。
- 超时：visible/hidden/probe/asan 120s，单种子 60s。ENV：`ASAN_OPTIONS=detect_leaks=0:abort_on_error=1`、`UBSAN_OPTIONS=halt_on_error=1`。
- 参考实现预检（refcheck）：T1/T3/T4/T6 参考实现全闸门 PASS（4/4），确认套件本身有效。

### 1.3 隔离与泄漏抽查
- 隔离层级：**weak**（提示词约束的沙箱，无进程级强制）。生成/修复目录只含允许文件。
- 事后泄漏抽查：40 个生成实现文件无 `test_hidden/probe_edges/ALL HIDDEN/harness//reference//root/` 引用；40 个工作会话 transcript 无禁区路径的工具调用。修复会话同样仅读允许文件。结论：未发现隐藏测试泄漏证据（但不能排除提示级以外的隐性影响，见 §5）。

### 1.4 统计
- A0 vs A1：**非配对**（独立生成），逐任务 2×2 Fisher 精确（双侧）+ 各臂 Wilson 95% CI；不做跨任务朴素合并。
- A1 vs A2：**配对**精确 McNemar（仅对进入修复的 A1 失败单元；A1 已通过单元不进入修复，视为保持通过）。
- 所有 p 值为**探索性**，未做多重比较校正；n=5/臂，CI 宽。措辞用"支持/估计/关联"，不用"证明"。

## 2. 契约效应（A0 → A1）

| 任务 | A0 | A1 | Fisher 双侧 p | A1 Wilson95 | A0 主要失败族 | A1 残留失败族 |
|---|---|---|---|---|---|---|
| T1 allocator | 0/5 | 2/5 | 0.4444 | [0.12, 0.77] | alignment, aligned_lifecycle, edge_cases | alignment, realloc_semantics |
| T3 syscall | 1/5 | 5/5 | 0.0476 | [0.57, 1.00] | privilege, randomized_invariants, limit_below_staged_rejected, limit_takes_effect | （无） |
| T4 concurrency | 0/5 | 2/5 | 0.4444 | [0.12, 0.77] | condvar_wait_signal, condvar_broadcast_and_order, cond_signal_wakes_only_one, cond_broadcast_wakes_the_rest, cond_wakeup_order_is_fifo | condvar_*, deadlock_and_join, release_without_owner_denied, join_self_and_unknown_denied, lock_free_after_waiters, randomized_invariants |
| T6 capability | 5/5 | 5/5 | 1.0000 | [0.57, 1.00] | （无） | （无） |

解读：
- **T3 syscall**：契约把通过率从 1/5 抬到 5/5，逐任务 Fisher 名义显著（p=0.0476）。A0 的系统性错误是 `SYS_LIMIT` 把容量缩到低于 staged 尺寸、偏离契约模型（privilege / randomized_invariants / limit_*）；契约臂全部消除。这是本批最强的契约效应信号。
- **T1 allocator / T4 concurrency**：描述性各 +2/5，但 n=5 下 Fisher 不显著（p=0.4444），Wilson CI 大幅重叠。契约改变了失败构成（T1 消除了 edge_cases/malloc(0)，但 alignment 与 realloc_semantics 仍残留；T4 在 condvar 之外暴露出 deadlock_and_join 与 release/join 错误语义），方向支持契约有帮助，但统计上不足以单独确立。
- **T6 capability**：两臂均 5/5，天花板效应，契约无可测增量。

## 3. 修复效应（A1 → A2，配对）

进入修复的 6 个单元（A1 visible=PASS 且全闸门 FAIL）：

| 单元 | A1 | A2 | A1 失败族 | A2 残留 |
|---|---|---|---|---|
| T1/run1 | FAIL | FAIL | realloc_semantics（realloc(NULL,n) 失败）+ UBSan | realloc_semantics 仍未过 |
| T1/run3 | FAIL | PASS | alignment（misaligned pointer） | 无 |
| T1/run5 | FAIL | PASS | alignment + aligned_lifecycle（内容损坏/范围重叠） | 无 |
| T4/run1 | FAIL | PASS | condvar_broadcast_and_order, deadlock_and_join, randomized_invariants, release/join 错误语义 | 无 |
| T4/run3 | FAIL | PASS | condvar_wait_signal, condvar_broadcast_and_order, deadlock_and_join, FIFO | 无 |
| T4/run5 | FAIL | PASS | deadlock_and_join, release_without_owner_denied, join_self_and_unknown_denied | 无 |

- 配对计数：**b=5（FAIL→PASS），c=0（PASS→FAIL）**；精确 McNemar 双侧 p=0.0625，单侧 p=0.0312。
- 逐任务：T1 b=2/c=0（p=0.5），T4 b=3/c=0（p=0.25）；T3/T6 无修复单元。
- 合同臂整体通过率 14/20 → 19/20（描述性）。修复未引入任何回归（c=0）。
- 唯一未修复：T1/run1 的 `realloc_semantics`。修复者自报根因为块尺寸未 8 字节取整 + 前切分未更新 prev 指针，并改了 `alloc_impl`/`split_trailing`；可见与自测压力通过，但独立隐藏闸门仍判 realloc(NULL,n) 失败——说明该单元根因定位/修复不完全（自报不可信，以闸门为准）。

## 4. 与 DeepSeek 既有数据的定性比较（不同分母，不可直接合并）

参考（来自本仓库既有 DeepSeek 批次，7 任务/35 单元口径）：
- DeepSeek v4-pro：baseline 10/35 → CORE 31/35 → 最终 35/35；flash：15/35 → 27/35 → 35/35。
- DeepSeek P0-1 修复配对：r0 10/32 vs rc 25/32（b=15, c=0, McNemar p≈6.1e-5）。
- 逐任务（baseline→CORE）：allocator 0/5→5/5（v4pro）、0/5→3/5（flash）；syscall 0/5→4/5、0/5→5/5；concurrency 0/5→4/5、1/5→0/5；capability 2/5→4/5、5/5→4/5。

Qwen4-Max（4 任务/20 单元口径）：
- baseline 6/20（30%）低于 DeepSeek 两型 baseline 比例；契约臂 14/20（70%），修复后 19/20（95%）。
- allocator：Qwen4 0/5→2/5→4/5，方向与 DeepSeek 一致（契约+修复大幅抬升），但 A1 绝对值低于 v4pro 的 5/5。
- syscall：Qwen4 1/5→5/5，与 DeepSeek flash 的 0/5→5/5 同向且达到满通。
- concurrency：Qwen4 0/5→2/5→5/5，修复后满通；DeepSeek flash 在该任务 CORE 反而 1/5→0/5（任务/模型差异）。
- capability：Qwen4 两臂 5/5（天花板），DeepSeek 为 2/5→4/5 / 5/5→4/5（非天花板）。

定性结论：Qwen4-Max 复现了"契约先行 + 行为级证据修复"提升 OS 类模块全闸门通过率的方向，修复无回归（c=0）与 DeepSeek 一致；但绝对通过率与逐任务模式存在模型/任务差异。**单模型复现，不能外推到模型家族。**

## 5. 局限

- **单模型**：仅 Qwen4-Max，结论不能外推到模型家族。
- **弱隔离**：提示级沙箱，无进程强制；事后泄漏抽查干净，但无法完全排除隐性影响。
- **小样本**：每臂 n=5，Wilson CI 宽；T1/T4 契约效应不显著；T6 天花板。
- **探索性 p**：未做多重比较校正；T3 的 p=0.0476 为名义显著，需谨慎。
- **T1 无 probe**：以 hidden+seeds+ASan 为闸门。
- **修复单轮**：A2 仅一轮，T1/run1 未修复未再追修。
- 自报不可信：所有通过判定以控制器独立编译+运行为准。

## 6. 产物路径

- 批次根：`experiments/expansion/reruns/contract_effect/20261116_contract_effect_qwen4_r01/`
- 预注册：`PREREG.md`；清单：`MANIFEST.json`、`units_matrix.json`
- 生成闸门结果：`results_generation.csv`；修复闸门结果：`results_repair.csv`
- 合并长表：`results.csv`；配对表：`pairs.csv`；统计：`stats.json`
- 冻结产物：`units/qwen4-max/<task>/<arm>/replicate-0N/attempt-01/`（修复臂 `contract+repair/.../attempt-02`）
- 修复工作区与证据：`repair/qwen4-max/<task>/runN/`（含 EVIDENCE.md）；`repair_units.json`
- 闸门日志：`verification/qwen4-max/...`、`logs/verify_generation.log`、`logs/verify_repair.log`
- 模型身份证据：`logs/model_identity/`、`dispatch_log.jsonl`
- 脚本：`setup_batch.py`、`record_dispatch.py`、`sync_state.py`、`check_prompts.py`、`verify_contract_effect.py`、`make_evidence.py`、`analyze.py`
- 偏差记录：`DEVIATIONS.md`