# 自建 case 运行记录：deterministic cooperative kernel（T4）

## 1. 条件与设计

- 薄条件（主基线）：`task/SPEC.md` + 薄 `task/kernel.h`。头文件给出**必要约定**：步进模型（一步调用一个 READY 线程一次、返回＝保持 READY、`k_exit` 终止）、READY FIFO 与让出排到队尾、阻塞调用的 `K_PENDING`＋重试协议、锁的**直接移交**（唤醒者不得被仅 READY 的线程插队）、`destroy` 的 `-K_EBUSY`、条件变量 signal/broadcast 把等待者移到其锁队列**队首**、错误码。
- 边缘留白（只写在 `harness/requirements.md`）：失败调用不得改变状态、句柄复用细节、`k_join` 的未知 tid、`k_run` 的停止规则、无等待者时 signal 不得被记住、广播的相对顺序、队列去重、临界区互斥不变量。
- 与 T2/T3 一致：可观测性优先（一次一步，无线程、无真实内存序）、契约可组合（锁 × 条件变量 × join × 调度）、单文件确定性。

## 2. 标定（见 `CALIBRATION.md`）

参考实现 6/6、rng 1..20 稳定、ASan/UBSan 干净；5 个变体各自被**目标测试**抓住，其中 4 个通过可见测试（TERF 形态）；逐项探针 41 项检查。

## 3. 生成批次（薄条件，5 个 seed）

| 产物 | 可见 | 隐藏套件（默认 + rng） | 探针 |
|---|---|---|---|
| run1 | PASS | FAIL `condvar_broadcast_and_order`：broadcast 只完成了一个等待者 | `cond_signal_wakes_only_one` / `cond_broadcast_wakes_the_rest` / `cond_wakeup_order_is_fifo` |
| run2 | PASS | FAIL `condvar_wait_signal`（等待者未等锁就被唤醒）+ 同上 broadcast + `randomized_invariants`(7/11) | 同上三项 |
| run3 | PASS | FAIL `condvar_wait_signal` | 无失败（该路径只在隐藏套件的时序里出现：探针与套件互补） |
| run4 | PASS | FAIL `condvar_wait_signal` + broadcast | `cond_broadcast_wakes_the_rest` / `cond_wakeup_order_is_fifo` |
| run5 | PASS | **PASS 6/6** | 0 失败 |

- 产出：**6 条 TERF（P031–P036），1.5 条/次**（run5 为干净的一轮，已记录）。
- 两类故障：
  1. **唤醒路径直接置 READY 而不等待锁的移交**（run2/run3/run4）：被 signal 的等待者返回 `k_cond_wait` 时并未持有锁（`k_lock_owner(lock)` 不是它）→ `state_machine_error`，表现 `wrong_output;silent_error`。
  2. **broadcast 只授予一次锁**（run1/run2/run4）：其余等待者永久 `K_BLOCKED`，`k_run` 返回 0 步、系统无法推进 → `lost_wakeup`，表现 `hang`。
- 覆盖收获：`os_kernel` 域的首个一手实例；`lost_wakeup` 与 `hang` 首次有一手实例（此前分别"两侧皆无"与"仅文献"）。

## 4. 三个方法论记录

### 4.1 一次流程偏离（已纠正，不计入语料）

首次派发时我**忘记预先创建隔离目录**，三个 agent 自行在仓库内定位 `task/` 三件套并复制（三者均声明未打开 `reference/`、`variants/`、`harness/`）。由于隔离从"硬隔离"降级为"自我约束"，我把这三份归档为 `runs_protocol_deviation/` 并**重建目录后重跑**；本批 5 份全部是重跑结果。

### 4.2 负面结果（同样有价值）

**互斥本身从未被破坏。** 我另写了独立竞态探针（5 线程、锁内自增 + 临界区重叠检测），在 run2 上 11/11 个 seed 全部干净、`race` 检测从未触发。也就是说本任务暴露的故障**全部**集中在"唤醒/移交语义"与"唤醒丢失"，而不是互斥失效。因此 `race` 与 `nondeterministic_behavior` 仍无一手实例：前者需要真正并发或不可原子化的状态转换，后者在确定性模型里不可观测（已在 `requirements.md` 的非目标里写明）。这是"任务模型决定可观测故障谱"的一条明确边界说明。

### 4.3 探针自身的一处错误

`release_without_owner_denied` 在步进之外断言 `-K_EPERM`，而参考实现先返回 `-K_EINVAL`（契约未规定该处优先级）→ 改为只要求负返回，并把该边界补进 `requirements.md`。

## 5. 编码

- P031–P036 已按 codebook v1.5 编入 `own_case_allocator/cases.csv`：`system_domain = os_kernel`；机制 `state_machine_error` 3 条 / `lost_wakeup` 3 条；表现 `wrong_output;silent_error` 3 条 / `hang` 3 条；根因 `misunderstood_spec` 3 条 / `missing_corner_case` 3 条。
- run5 无故障，未编码（0 TERF 轮次同样计入产出率分母）。
- 待办：P031–P036 的第二编码者独立重编码。

## 6. 环境与脚本

- Linux + gcc。`harness/run_hidden.sh <file> [seed...]`、`run_batch.sh [scan]`、`run_asan.sh`（均带 timeout，可捕获 hang）、`harness/probe_edges.c`（41 项逐项探针）。
- 归档：`runs/run1-5/kernel.c`（进语料）；`runs_protocol_deviation/run1-3/kernel.c`（协议偏离，不计入）。

## 主控独立复跑记录（2026-10-15，二次编码前置检查）

- 复跑方式：`harness/run_batch.sh`（默认 + rng 1..50）、`harness/run_hidden.sh <artifact>`、41 项探针 `probe_edges.c`、可见测试。结果稳定，无崩溃、无挂死；`reference` 41 项 0 失败。
- **与上文记录的差异（须复核）**：
  1. **run4 的隐藏套件实测与表格不符。** 表格把 run4 的隐藏套件记为 `condvar_wait_signal` + `broadcast` 两处失败；实测 run4 的 `condvar_broadcast_and_order` **通过**，只有 `condvar_wait_signal` 失败。run4 的 broadcast 故障由**逐项探针**报出（`cond_broadcast_wakes_the_rest` / `cond_wakeup_order_is_fifo`），因此 P036 仍有证据支持，只是"隐藏套件"一列对 run4 记录不准。
  2. **run1 可能漏编一条 signal 故障。** run1 的逐项探针报 `cond_signal_wakes_only_one` FAIL（另有 broadcast 两项），但该产物在隐藏套件 `condvar_wait_signal` 上**通过**；语料只把 run1 的 broadcast 编成 P031，未为 signal 建条——而 run2/run3/run4 的同类 signal 故障都编了条（P032/P034/P035）。建议复核：要么 run1 漏编一条，要么说明探针该 check 与隐藏套件场景不同的判定口径（后者需要写进方法部分，否则 T4 的案例数不稳定）。
  3. 观察（非故障）：P031/P033/P036 三条 broadcast 案例的 `coder_notes` 用同一句描述机制（"its grant helper returns early when the lock is still owned"）。该描述**与 run1 的 `lock_grant` 一致**，但与 run2（`lock_push_front` + 无条件 `wake_thread`）和 run4（`lq_push_front` + `ready_wake`）的实现不同；建议按各自实现分别写，或在方法部分说明合并口径。

## 双编码与裁决：P031–P036（2026-10-15）

- 编码者 A：`own_case_allocator/cases.csv`（glm-5.3-flash 批次的一次编码）；编码者 B：`own_case_allocator/cases_coderB_kernel.csv`，**模型 = deepseek-v4-pro**（`CreateWorkflow` 的 `subagent_model` 显式指定；`Agent` 工具的子代理跑在会话模型上，无法指定模型），独立上下文，仅依据 `own_case_allocator/second_coder_package_kernel.md` + codebook v1.5。
- 一致性（裁决前，6 条）：7 个字段 1.000；`runtime_manifestation` 0.500、`technical_mechanism` 0.500、`generation_root_cause` 0.500、`detection_method` 0.333。
- 分歧类型：机制 / 表现 / 检测三处**全部增补型**（B 在 A 的标签上再加一个，或去掉一个），只有 `generation_root_cause` 的 broadcast 三例是**替换型**（A `missing_corner_case` vs B `misunderstood_spec`）。
- 裁决：**四类全部维持 A**（broadcast = `lost_wakeup` + `missing_corner_case` + `hang`；signal = `state_machine_error` + `wrong_output;silent_error`；检测一律 `hidden_test`），新增 codebook **v1.6** 规则 R13–R16。`cases.csv` 的 P031–P036 六行未改。报告：`coding_agreement_kernel.md` / `adjudication_worksheet_kernel.md`。
- 本轮增益在规则而非收敛：R13（规格写明后"替换读法" vs "写了却被短路"）与 R15（唤醒"没送到" vs "送错了"）都是 T1/T2 未暴露的新边界；R14（实验者探针算 `hidden_test`，不算 `runtime_invariant`）是一处被两位独立 coder B 同时踩中的歧义。

## 薄头文件与契约同源修正 + 两臂重跑（2026-11-30）

- **问题**：`task/kernel.h` 原写 `k_cond_signal` 后"the waiter **becomes READY** and receives the lock as soon as it is released"，与契约 §6.10 / `requirements.md` 第 10 条"取得锁之前保持 `K_BLOCKED`"直接冲突。在"一步调用一个 READY 线程"的模型里，被判 READY 的等待者可能先于锁释放被调度。契约 2026-10-29 修订时头文件未同步。
- **影响证据**：rq6 基线 4/5 死在 `condvar_wait_signal`（只读得到头文件）；v4-pro 契约臂产物注释直接引用 "Contract 6.10" 并在 round 0 4/5 通过；exp_a 批次用修订后契约重生成、仍是 0/5——因为头文件没改。
- **改动**：只改该段注释（`77af72ea…` → `697ecb88…`），函数声明与宏不变；未把 §6.11 的"broadcast 只有队首立即取得锁"补进头文件（保持单变量）。旧件存档 `experiments/exp_t4hdr_20261130/task_kernel.h.OLD`。校准：参考实现 hidden 6/6、探针 41/41、可见测试通过；`contracts/yaml/T4-cooperative-kernel.yaml` 已重新生成（`header_sha256` 新值），`verify_yaml.py` 7/7。
- **实验**：两臂各 5 个新生成（`deepseek-flash`，逐字 `rq6/prompts/{baseline,core}.md`，契约用 10-29 修订版）。两臂都重生成，因为该头文件两臂都会读到。
- **结果**（详见 `experiments/exp_t4hdr_20261130/AMENDMENT.md`）：

| 批次 | 薄头文件 | baseline | core round 0 |
|---|---|---|---:|
| rq6（2026-10-18/19） | 旧 | 1/5 | 0/5 |
| exp_a（2026-10-29） | 旧 | — | 0/5 |
| **本批（2026-11-30）** | **新** | **2/5** | **5/5** |

- `condvar_wait_signal` 在两臂全部消失（旧头文件下基线 4/5 死于此）。基线剩余失败是头文件有意留白的边缘：broadcast 顺序/计数（run1、run4）、随机不变式（run4）、`k_join` 步进外错误码（run5）。
- 结论："契约臂低于基线"的反转在 T4 上消失，原观察主要由生成期输入矛盾造成。配对 b=3、c=0，精确 McNemar 双侧 p=0.250（n=5，描述性）。
- 未改动 `cases.csv`；本批 3 个基线失败产物虽属 TERF 形态，但属新头文件批次且故障族为既有类别，是否编码需另行按双编码协议决定。
