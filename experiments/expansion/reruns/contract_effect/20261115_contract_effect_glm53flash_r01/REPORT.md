# 契约有效性对照实验报告（GLM 5.3 flash）

批次：`20261115_contract_effect_glm53flash_r01`
模型：`new-provider-2/glm-5.3-flash`，推理档 `max`（`CreateWorkflow` 的 `subagent_model`）
设计：4 任务 × 2 生成臂 × 5 个独立上下文 = 40 个生成单元；A2 只对 A1 隐藏闸门失败做一轮修复。
预注册：`PREREG.md`（任何生成之前写入）；偏离：`DEVIATIONS.md`；逐单元数据：`results_A0_A1.csv`、
`results_A2.csv`、`results_combined.csv`；统计：`analysis.json`、`SUMMARY.md`。

**单模型复现：本批只有 GLM 5.3 flash，不能外推到模型家族。** 该模型由 `new-provider-2`
（火山引擎 plan）提供，与历史批次同名模型不能证明是同一服务端权重。

## 1. 臂与判定

- **A0 baseline**：单元只有 `task/SPEC.md`、头文件、`test_visible.c`；提示词
  `rq6/prompts/baseline.md` 逐字。
- **A1 contract**：多一个逐字复制的 `contract.md`；提示词 `rq6/prompts/core.md` 逐字。
  契约哈希：T1 `510795ab…`、T3 `1b2adc97…`、T4 `456d5cd4…`、T6 `2e9c8c12…`（全文见 `PREREG.md`）。
- **A2 contract+repair**：只修 A1 中 visible 通过、但 hidden / rng 1..20 / probe / ASan
  任一失败的产物；一轮根因修复；`EVIDENCE.md` 由主控生成，不含 hidden 源码。
- **gate**：visible `VISIBLE TESTS PASSED` + hidden `ALL HIDDEN TESTS PASSED` +
  rng 1..20 全过 + probe 0 失败（T1 无 probe，记 n/a）+ ASan/UBSan 无诊断文本。
  所有 gate 由主控独立复跑；四个套件的参考实现正对照 **4/4 全绿**
  （`verification/controls/results_controls.csv`）。

## 2. 主结果

### 2.1 每任务 × 臂 PASS 数（每格 n=5）

| task | A0 baseline | A1 contract | A2 contract+repair |
|---|---|---|---|
| allocator（T1） | 0/5 | 3/5 | **5/5** |
| syscall（T3） | 0/5 | **5/5** | **5/5** |
| concurrency（T4） | 0/5 | 4/5 | **4/5** |
| capability（T6） | 3/5 | **5/5** | **5/5** |
| **合计** | **3/20** | **17/20** | **19/20** |

Wilson 95% CI：A0 3/20 = 0.052–0.360；A1 17/20 = 0.640–0.948；A2 19/20 = 0.764–0.991。

### 2.2 A0 → A1：契约单独效应（独立重复，非配对）

| task | A0 | A1 | 风险差 | Fisher 精确 p | OR（Haldane） |
|---|---|---|---|---|---|
| allocator | 0/5 | 3/5 | +0.60 | 0.167 | 15.4 |
| syscall | 0/5 | 5/5 | +1.00 | 0.0079 | 121 |
| concurrency | 0/5 | 4/5 | +0.80 | 0.0476 | 33.0 |
| capability | 3/5 | 5/5 | +0.40 | 0.444 | 7.86 |

- 合并（描述性）：A0 3/20 vs A1 17/20，Fisher **p = 1.94×10⁻⁵**，OR = 32.1。
- 混合效应 logistic（任务随机截距，Gauss–Hermite 边缘似然；本机无 statsmodels）：
  β_arm = 5.378（SE 2.063），**OR = 216.7，95% CI 3.80–12,349**，任务随机截距
  SD = 1.31。区间极宽、OR 量级不可过度解读；方向与 Fisher 一致。
- 固定效应敏感性（任务固定效应，naive SE）：完全分离，OR 不可解释，未报告。
- 小样本：每格 n=5；只有 syscall 与 concurrency 在未校正的 α=0.05 下单任务显著，
  allocator 与 capability 不显著；4 个任务做多重比较未校正，全部 p 值标注为探索性。

### 2.3 A1 → A2：修复增量（同一产物配对）

- 进入修复：**3** 个单元；修复后通过：**2** 个（allocator r4、r5）。
- A1 17/20 → A2 19/20；McNemar b=2（A1 fail→A2 pass）、c=0（A1 pass→A2 fail），
  精确 **p = 0.5**。
- 修复成功率 2/3 = 66.7%（Wilson 95% CI 0.208–0.939）；n=3，只能描述。
- A2 是“契约臂 + 修复”的流水线，不是随机化臂；不能把 19/20 与 17/20 的差单独归因于
  “修复能力”，它同时包含“只修失败单元”的选择。

## 3. 失败模式

### 3.1 baseline（A0）

| task | 失败形态（单元数） |
|---|---|
| allocator | `edge_cases` 5/5（`malloc(0)` 未返回 NULL）；`alignment` 2/5（含对齐块重叠） |
| syscall | `privilege` 5/5；`pointer_validation` 2/5；`randomized_invariants` 5/5；probe `limit_below_staged_rejected` 5/5、POP 指针/范围 2/5 |
| concurrency | `condvar_wait_signal` 5/5；`condvar_broadcast_and_order` 3/5；`basic_mutual_exclusion` 1/5；`randomized_invariants` 1/5；probe 唤醒/顺序/锁释放 2/5 |
| capability | 3/5 全过；2/5 仅 sanitizer 失败：`capability.c:258` / `:266` 向 `memcpy/memset` 传 NULL（UBSan `null pointer passed as argument 2`） |

A0 的共同点在**薄头文件没写的义务**：零长度/非法对齐、POP 整段区间校验、容量不得低于已暂存、
signal/broadcast 的唤醒顺序与不丢唤醒、NULL 缓冲区。它们都不是新加的功能要求，而是契约里
写成明文的正确性条件。

### 3.2 contract（A1）残余失败：3/20

1. **allocator r4 — `alignment: overlapping usable ranges`**
   - 契约规则 3/4 写明对齐与“两个活分配不得重叠”。修复代理定位：`allocator_aligned_alloc`
     的自然对齐分支把 `u = b` 直接返回，却没有把该块标记为 live（`used=1`、`magic`），
     下一次分配把同一块体再次发出。A2 已修好（hidden 6/6、rng 20/20、ASan clean）。
2. **allocator r5 — SIGSEGV / UBSan misaligned `struct span`**
   - UBSan：`allocator.c:66:30: member access within misaligned address
     0x2323232323232323 for type 'struct span'`；hidden 默认退出 -11，seed 8 挂死，
     其余 seed 崩溃。修复代理定位：`span_take` 的剩余 span 大小写成
     `s->size - (region - sizeof(span_t))`，多算一个 `sizeof(span_t)`，用户字节因此覆盖
     下一个 span 的节点，free list 指向被 `#`（0x23）填充的内存；同时把线性块查找改为
     固定静态哈希索引，消除 hang seed 的 O(n) 停顿。A2 已修好（hidden 6/6、rng 20/20、
     ASan clean）。
3. **concurrency r3 — `condvar_broadcast_and_order` + 4 个 probe**
   - hidden：broadcast 没有唤醒两个等待者；probe：`cond_signal_wakes_only_one`、
     `cond_broadcast_wakes_the_rest`、`cond_wakeup_order_is_fifo`、`lock_free_after_waiters`。
     契约 §5.3（释放直接移交队首）、§6.10（signal 移到锁队列队首）、§6.11（broadcast 按 FIFO、
     只有队首立即取得空闲锁）、§6.12（唤醒不得丢失）都写明。修复代理定位：唤醒授予被绑定在
     “重新发起 `k_cond_wait`”上，被唤醒线程若先走回 `k_lock_acquire` 会一直 READY 占锁，
     唤醒丢失。A2 修好了 broadcast/order 与全部 probe，但 `randomized_invariants`
     （not every randomized worker exited）仍失败 → **no_fix**（A2 只做一轮，不追加）。

### 3.3 契约缺口判断

本批所有 A1 残余失败都能映射到**已写明**的契约条款（allocator 规则 2–4/8；concurrency
§5.3/§6.10/§6.11/§6.12），没有观察到“契约没写、隐藏套件却要求”的失败。这是一个
**有界观察**：只有 3 个残余失败，不能据此估计契约缺口的总体比例；T5/T9b/T14 未纳入。

## 4. 解释与限制

- **契约的单独效应很大且方向一致**：合并 3/20 → 17/20（Fisher p=1.94×10⁻⁵）。但任务异质：
  syscall、concurrency 单独显著；allocator p=0.167；capability baseline 已 3/5，出现天花板。
  这把“契约有效”限定为“在这四个任务、这个模型、n=5/格下的支持”，不是普遍定律。
- **修复增量是描述性的**：3 个失败中 2 个修好；McNemar p=0.5，样本太小，不能声称修复有效；
  能说的是“这两个根因可在给定 EVIDENCE 下被定位并修好，第三个只修好了可观测的 probe 层”。
- **统计限制**：4 个任务组、每格 5 个独立上下文；混合模型方差估计不稳定，OR 区间极宽；
  固定效应模型完全分离。Fisher/McNemar 是 exact，但 n 小；多重比较未校正，全部探索性。
- **模型限制**：单模型，不能外推到模型家族；模型 ID 与历史同名模型不能证明同一权重；
  与 doubao/kimi 共用火山引擎 plan，期间有约 2.4 小时 `rate_limited` 退避与一次宿主中断，
  已用同一 run 恢复（`DEVIATIONS.md` D2/D3）。
- **覆盖限制**：只测 T1/T3/T4/T6（有已验证契约的任务）；不做 A3 `baseline+repair`；
  不重新做契约公平性审计；A2 只做一轮；未覆盖 T5/T9b/T14。
- **证据等级**：所有 PASS/FAIL 由主控编译/运行判定（确定性）；修复根因文字来自修复代理，
  主控只核对 diff 与最终 gate，**不把根因叙述当作独立验证**；契约缺口分类是判断，不是
  确定性检查。

## 5. 产物与复现

- 冻结产物：`units/new-provider-2--glm-5.3-flash--max/<task>/<arm>/replicate-0N/attempt-01/`
  （含 `task/`、`contract.md`、实现、`report.json`）。
- 原始日志：`verification/new-provider-2--glm-5.3-flash--max/<task>/<arm>/replicate-0N/`
  （visible/hidden/seed/probe/asan 的 stdout/stderr/exit）。
- 修复工作区与 EVIDENCE：`repair/new-provider-2--glm-5.3-flash--max/...`。
- 复验命令：
  ```sh
  python3 verify_contract_effect.py            # A0/A1
  python3 verify_contract_effect.py --repair   # A2
  python3 analyze_contract_effect.py           # 合并与统计
  ```
- MANIFEST 记录模型/档位、workflow run ID、提示词/契约/任务/harness/结果文件的 SHA-256。

## 6. 可粘贴摘要（10–15 行）

1. 批次 `20261115_contract_effect_glm53flash_r01`；模型 GLM 5.3 flash（`new-provider-2`，
   档位 max）；4 任务 × 2 臂 × 5 独立上下文 = 40 个生成单元，A2 只修 3 个 A1 失败。
2. 每任务 A0/A1/A2：allocator 0/5 → 3/5 → 5/5；syscall 0/5 → 5/5 → 5/5；
   concurrency 0/5 → 4/5 → 4/5；capability 3/5 → 5/5 → 5/5。
3. 合计 A0 **3/20**、A1 **17/20**、A2 **19/20**。
4. 契约单独效应：合并 Fisher **p=1.94×10⁻⁵**，OR=32.1；混合随机截距 logistic
   OR=216.7（95% CI 3.80–12,349；4 个任务组，区间极宽）。
5. 分任务 Fisher：syscall p=0.0079、concurrency p=0.0476 显著；allocator p=0.167、
   capability p=0.444 不显著（n=5/格，未校正多重比较）。
6. A1 残余失败 3/20：allocator 对齐块重叠；allocator span 尺寸多算导致 free list 被
   `#` 覆盖（UBSan）；concurrency broadcast/唤醒顺序。
7. 三者都落在**已写明**的契约条款上；未观察到“契约没写但隐藏套件要求”的失败（有界观察）。
8. A2：3 个进入修复，2 个修好（allocator r4/r5），concurrency r3 只修好 probe，
   `randomized_invariants` 仍失败 → no_fix；McNemar p=0.5，修复增量不显著。
9. 最值得注意的失败模式：契约能消除“薄头文件没写的义务”，但**不能消除**契约已写明、
   模型仍漏的实现级记账错误（对齐块标记、span 尺寸、唤醒授予）。
10. 支持：在这四个任务、这个模型、n=5/格下，契约显著提高隐藏义务通过率；修复对个别
    失败有效但样本不足。
11. 不能支持：外推到其它模型/任务家族；契约缺口的总体比例；修复的普遍有效性；
    A2 19/20 与 A1 17/20 的差不能单独归因于修复（A2 只修失败单元）。
12. 运行条件：单模型；与 doubao/kimi 共用 quota，期间 rate_limited 约 2.4 小时并有一次
    宿主中断，均用同一 run 恢复；未改契约/任务/harness，未动论文与项目记忆。
