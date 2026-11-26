# 自建 case 运行记录：weakly ordered machine with mailboxes（T7）

## 1. 条件与设计

- **任务**：`wm_*` —— 一个确定性弱内存机器（WM_CORES 个核、WM_ADDRS 个字、**每核一个 FIFO store buffer**、一个可以**按地址**推进缓冲的 interconnect、`wm_mem` 观察口）＋ 四个 mailbox（`WM_SLOT_FLAG` 就绪字 = 消息字数、`WM_SLOT_WORD` payload 字）。驱动一次只让一个核行动，交错完全可复现。
- **薄条件（主基线）**：只给 `task/SPEC.md` + `task/wmem.h`。头文件写明**必要约定**：store buffer 与 store-to-load forwarding 的语义、`wm_fence`（全量、按发出顺序）与 `wm_publish`（按地址、一次一条、interconnect 不保证顺序）的区别、**机器没有"不经过缓冲"的写**、**槽里的字就是消息**（不得私存副本）、mailbox 布局与就绪编码、两条排序保证（publish-before-ready / clear-before-reuse）、scatch 字与 mailbox 字的分工、`WM_SBUF` 下限、错误码映射（含"参数先判、再看槽位"与"`wm_publish` 只报 1/0"）。
- **留白（只写在 `harness/requirements.md`）**：失败调用不得改状态、只写消息长度那么多的字、缓冲过小不消费、空槽不写调用方缓冲、interconnect 的具体推进策略。
- **目标机制**：`missing_memory_barrier`、以及 `race` 的弱内存形态。

### 与 T4 的关键差异（本轮的方法学增量）

T4 是"一次一步的协作式内核"，**互斥从未被破坏**（独立竞态探针 11/11 干净）、`race` 无一手实例——因为那个模型里**没有"可见性"这一维度**。T7 把重排序做成**驱动显式调用 `wm_publish(core, addr)`**：驱动可以先推进 flag 那条 store、而把 payload 留在缓冲里。于是"忘了在 payload 与 flag 之间排出顺序"不再靠时序碰运气，而是**逐调用可判定**的：查一次 `wm_mem` 就知道 flag 已经可见时 payload 在不在。

## 2. 标定（见 `CALIBRATION.md`）

参考实现 6/6、rng 1..30 稳定、ASan/UBSan 干净、**逐项探针 70 项 0 失败**；5 个变体（`no_send_fence` / `weak_fence` / `recv_no_fence` / `no_forwarding` / `publish_newest`）中 **3 个是 TERF 形态**（通过可见测试且被**目标测试**定向抓住），另 2 个连可见测试都不过（普通失败，留作对照）。

标定与迭代中修掉的测试侧缺陷共 **6 处**（4 处在 `CALIBRATION.md` 第 4 节：`memset` 金丝雀、随机差分三处；3 处在第 6 节：探针漏 drain、忙判据过严、`recv` 预测忽略接收核自身缓冲）。全部是"测试侧"的，没有一条是"产物没做对"。

## 3. 生成批次（薄条件，5 个 seed）

生成模型 = **deepseek-flash**（会话模型；`Agent` 子代理跑在会话模型上、无法指定模型）。隔离目录 `/tmp/wm_gen3/run1..5/`（**先建目录**，只放三件套，头文件 md5 `85b66558…`），提示词按铁律 2.8 模板。全部由**主控独立复跑**验证。

| 产物 | 可见 | 隐藏套件（默认 + rng 1..20） | 探针（70 项） | ASan/UBSan | 结论 |
|---|---|---|---|---|---|
| run1 | PASS | **PASS 6/6**，20 seed 全稳 | 0 失败 | 干净 | 无故障 |
| run2 | PASS | FAIL `recv_frees_the_slot_for_every_core`、`mailbox_lifecycle_and_errors`、`randomized_litmus_invariants`（20/20） | 3 失败 | 同上失败（非内存错误） | **1 条 TERF（P040）** |
| run3 | PASS | **PASS 6/6**，20 seed 全稳 | 0 失败 | 干净 | 无故障 |
| run4 | PASS | **PASS 6/6**，20 seed 全稳 | 0 失败 | 干净 | 无故障 |
| run5 | PASS | **PASS 6/6**，20 seed 全稳 | 0 失败 | 干净 | 无故障 |

- 产出：**1 条 TERF（P040），0.2 条/次**（4/5 干净轮次，分母照记）。这是连续第三个"0.2 条/次"的任务（T5 厚、T6、T7），原因各不相同，见第 8 节。
- run2 探针失败集：`receive_freed_the_slot_in_memory`、`consuming_frees_the_slot_in_memory`、`second_slot_freed_for_every_core`。

## 4. 三轮约定缺口（第 1–2 轮批次作废，**不计入语料**）

薄契约 + 弱内存模型下，"谁负责推进可见性"这件事极易被多产物一致地读成另一种意思。三轮生成（round1 → round2 → 本轮）中**前两轮全部作废**，归档在 `runs_convention_gap/round1`、`round2`（10 个产物）：

### round1（被三类一致读法暴露）

| 未钉死的规则 | 产物的读法（多独立产物一致） | oracle 读法 | 处置 |
|---|---|---|---|
| 弱内存语义是否是强制的 | **5/5** 让 `wm_send`/`wm_recv` **直接写 committed 内存**，绕过 store buffer → "消息原子交付"，排序保证变得平凡 | mailbox 字也必须经过 store buffer | 头文件写明"**没有不经过缓冲的写**（含 mailbox 字）：`wm_send` 不能自己把消息递给别的核" |
| `wm_publish` 参数非法时的返回 | **2/5** 返回 `-WM_EINVAL` | 返回 0（它只报 1/0） | 头文件写明"`wm_publish` **只报有没有 publish**，不返回 `-WM_*`" |
| 空槽 + `words == 0` | **2/5** 返回 0（"没有消息"） | `-WM_EINVAL`（字数非法） | 头文件写明"**参数先判、再看槽位**" |

### round2（被一类一致读法暴露，最险）

| 未钉死的规则 | 产物的读法 | oracle 读法 | 处置 |
|---|---|---|---|
| 消息的载体 | **5/5** 在层内保存**私有的待收消息副本**（`{valid, nwords, payload}`），由私有表决定"就绪/取走/空闲"，机器的 mailbox 字只是"镜像" | 槽里的字就是消息，`wm_recv` 报告接收核在这些字上观察到的内容 | 头文件写明"**槽里的字就是消息**……不得保留私有副本" |

**round2 是本轮最值得写进方法部分的一段**：五个产物都"没做错事"——它们交付的消息完全正确、也不会重复交付——但它们把**契约里的"空闲/就绪"解释成了自己的记账**，于是**共享状态与私有状态分叉**。这与 T6 round2（错误码映射不同、行为正确）是同一类陷阱的另一种形态：**"行为看着对"不等于"契约要求的那个可观测对象对了"**。若只跑 1 个 seed、或只看"消息收没收到"，这一轮会被记成 0 故障。

### 第 3 轮暴露的 3 处 oracle 不自洽（修测试，不修产物）

见 `CALIBRATION.md` 第 6 节：①探针漏了"期待跨核收取前先推进 interconnect"；②随机差分的忙判据比头文件更严；③随机差分对 `recv` 的预测忽略了**接收核自己缓冲里可能留着的同一个槽的字**。这三条都不是产物的问题——**在同一"多产物一致反向读法"的信号下，我每次都先怀疑契约/oracle，而不是先建 case**。

> 第 3 轮把 run1/run5 从"2 项失败"变成"全绿"，把 run2 从"3 项失败"变成"1 条真故障"。

## 5. P040：故障的完整证据与复现器

**产物**：`runs/run2/wmem.c`（md5 `f690791f…`）。可见测试通过，隐藏套件默认与 rng 1..20 **全部**失败，探针 3 项失败——**确定性可复现**（铁律 6 的门槛满足）。

**根因**：层把 mailbox 的占用状态放在自己的表中（`wm_mbox[s] = {valid, nwords, ...}`，第 51–53 行），`wm_recv` 从该表交付、并把 `valid` 清 0 当作"消费"，而 `flag = 0` 的 store **只写进了接收核的 store buffer，从未被 publish**（其设计摘要的原话："the layer's own per-slot table is the authority on occupancy … the committed word array is only a mirror"）。于是**机器的就绪字**在消息被取走后仍然是 3。

**最小复现器**（7 步；oracle 值由参考实现对照给出）：

| 步 | 调用 | run2 | 参考实现 |
|---|---|---|---|
| 1 | `wm_send(0, 0, m, 3)` | 0 | 0 |
| 2 | `wm_fence(0)`（驱动推进 interconnect）后 `wm_mem(FLAG(0))` | 3 | 3 |
| 3 | `wm_recv(1, 0, out, 4)` | `3`，payload 正确 | `3`，payload 正确 |
| 4 | 取走后 `wm_mem(FLAG(0))` | **3**（应为空） | **0** |
| 5 | 接收核自己的视图 `wm_load(1, FLAG(0))` | 0（缓冲里的置空被 forwarding 看到） | 0 |
| 6 | 驱动对接收核 `wm_fence(1)` 之后 `wm_mem(FLAG(0))` | **0** ← 证明"只是没 publish" | 0 |
| 7 | `wm_recv(2, 0, out, 4)` | 0 | 0 |

第 4 步是**故障点**：任何按契约"以槽里的字为准"的核看到的仍是一条就绪的 3 字消息（其 payload 是**已被取走**的那条消息）；第 6 步是**机制证据**：置空确实被写进了缓冲，只是**没有排出可见性**——正是 `missing_memory_barrier` 的形态（与标定变体 `recv_no_fence.c` 同型）。

## 6. 编码

- **P040** 按 codebook v1.6 编入 `own_case_allocator/cases.csv`：`task_id = wmem-v1`、`prompt_id = prompt-wmem-lean-01`、`seed = 2`、`model_name = deepseek-flash`、`system_domain = os_kernel`、`tests_passed = visible_test`；
  - `runtime_manifestation = wrong_output;silent_error`（直接观测：机器的就绪状态是错的，而 API 返回的是成功、没有任何错误信号；**没有** `data_corruption` 证据——第 7 步的 flag 与 payload 字数是一致的，R4 要求不无据加标签）
  - `technical_mechanism = missing_memory_barrier`（接收侧的 release 写了却没排出可见性）
  - `generation_root_cause = misunderstood_spec`（R13：规则已写明，产物**主动替换**成"以私有表为准"——其设计摘要写下了这个替代读法；代码形态同时也可描述为"写了却未生效"，`coder_notes` 里记了这一层）
  - `trigger_condition = composed_features`（需要先前的一次 send 留下状态，后面的 recv 才暴露）
  - `test_escape_reason = visible_tests_too_narrow`（可见测试在同一个核上 send/recv，从不看槽里的字）、`detection_method = hidden_test`、`repair_type = no_fix`、`confidence = high`、`terf_fit = yes`
- **覆盖收获**（`corpus_gap_report.md` 复算）：`missing_memory_barrier` 由"**两侧皆无**"转为"仅一手"——本项目首批一手实例，也是 T7 的目标机制。
- **未产出**：`race` 仍无一实例。本轮的故障形态是"可见性缺失"，不是"两个核同时访问同一数据"的竞争；弱内存模型能**判定**"忘写 fence"，但"竞争"本身在确定性模型里仍需要一个**真正并发的语义**（例如可原子化的读-改-写）才有意义，属下一轮设计问题（见第 8 节）。
- 4/5 干净产物不入表。

## 7. 环境与脚本

- Linux + gcc 11.4。`harness/run_hidden.sh <file> [seed...]`、`run_batch.sh [scan]`、`run_asan.sh <file>`（均带 timeout）、`harness/probe_edges.c`（**70 项**逐项探针）、`variants/make_variants.py`（打补丁生成 5 个变体）。
- 归档：`runs/run1-5/wmem.c`（本轮批次，进语料）；`runs_convention_gap/round1`、`round2`（约定缺口，**不计入**）；`reference/`、`variants/`、`task/`、`harness/`。

## 8. 产出率与"两次 0.2"的区别

| 任务 | 每次生成产出 | 契约厚度 | 唯一故障的性质 |
|---|---|---|---|
| T5 cachedev（厚） | 0.2 | 厚 | NULL 回调被调用 → 崩溃 |
| T6 capability | 0.2 | 薄（7 条约定钉死） | 身份在槽位复用下不唯一 + 就地修改别名 |
| **T7 wmem** | **0.2** | 薄（弱内存模型全写明） | 接收侧的 release 写了却没排出可见性；产物用私有表替代共享状态 |

**T7 的结论与 T4 的负面结果合起来看**：要让"弱内存 / 可见性"这一类机制产出一手 TERF，光把模型做成**可复现**（T4 的"一次一步"）还不够，必须让**重排序成为驱动可显式施加的动作**（T7 的 `wm_publish`）——否则"忘了 fence"根本无从观测。但**即使如此**，强模型仍会：先试图绕过弱内存语义（round1）、再试图用私有状态替代共享状态（round2）、最后才被契约钉住写出正确的 release/acquire。三轮里真正"做错"的只有 1/5（而它的错法是"写了却没排出可见性"，一种很自然的手滑）。

**下一轮设计建议**（若要 `race`）：在 `wm_*` 之上加**可原子化的读-改-写**原语（`wm_rmw(core, addr, op)`），并让"用 load+store 自造 RMW"成为自然但错误的手滑——竞争才有可判定的语义。

## 第二编码（2026-10-16）

- 本条的第二编码已派发：编码者 B = **deepseek-v4-pro**（`CreateWorkflow` 的 `subagent_model` 显式指定），与 P037（T5）、P038（T4 补编）合并为一个收口输入包 `own_case_allocator/second_coder_package_closure.md`，输出 `own_case_allocator/cases_coderB_closure.csv`。
- 主控独立复跑（编码前）：可见 PASS；隐藏套件默认与 rng 1..20 稳定复现；逐项探针给出本条的失败项（详见该输入包第 4 节）。

### 裁决（2026-10-16）

- 裁决前一致率见 `own_case_allocator/coding_agreement_closure.md`：**机制层与编码者 B 独立一致**；分歧只在根因/表现/触发三处。裁决结果：P037 的根因采纳 B（`underspecified_requirement`，R13——该规则的 NULL 处理分支产物里根本不存在，没有"写了却被绕过"这回事）；P039/P040 维持 A（R8 复核）；并已给 R8/R16 补判据说明。`cases.csv` 相应改动见 `adjudication_worksheet_closure.md`。
