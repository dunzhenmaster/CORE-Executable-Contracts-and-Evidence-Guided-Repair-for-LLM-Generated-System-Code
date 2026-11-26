# 标定记录：weakly ordered machine with mailboxes 隐藏套件（T7）

## 1. 方法

- 正确实现 `reference/wmem.c` 必须 6/6 通过隐藏套件、多 rng 稳定、ASan/UBSan 干净，并且**逐项探针 0 失败**。
- ≥4 个"每个只破坏一条契约规则"的变体（`variants/`，由 `variants/make_variants.py` 从参考实现打补丁生成）必须各自被**目标测试**抓住。
- 以"是否通过可见测试"区分 TERF 形态与普通失败。
- 契约公平性：薄头文件把**存储缓冲模型、interconnect 的重排序自由度、mailbox 布局与就绪编码、两条排序保证、错误码**全部写完（必要约定）；留白只留在 `harness/requirements.md`（参数边界、消费语义细节、scratch 字与 mailbox 字的分工）。

## 2. 结果

| 实现 | 可见测试 | 隐藏套件（默认 + rng 1..60） | 逐项探针（69 项） |
|---|---|---|---|
| `reference/wmem.c` | PASS | **PASS 6/6**，rng 1..60 全稳，ASan/UBSan 干净 | **0 失败** |
| `variants/no_send_fence.c`（send 不排序 payload 与 flag） | PASS | FAIL `publication_is_ordered_under_reordering`、`mailbox_lifecycle_and_errors`、`recv_frees_the_slot_for_every_core`、`randomized_litmus_invariants` | FAIL 6 项（`payload_precedes_readiness` 等） |
| `variants/recv_no_fence.c`（recv 的置空不 publish） | PASS | FAIL `recv_frees_the_slot_for_every_core`、`mailbox_lifecycle_and_errors`、`randomized_litmus_invariants` | FAIL 4 项（`receive_freed_the_slot_in_memory` 等） |
| `variants/publish_newest.c`（publish 取最新而非最早） | PASS | FAIL `store_buffer_and_forwarding` | FAIL 4 项（`publish_takes_the_oldest_for_that_address` 等） |
| `variants/weak_fence.c`（fence 只 publish 最新一条） | **FAIL** | FAIL 5 项 | FAIL 11 项 |
| `variants/no_forwarding.c`（load 不走本核缓冲） | **FAIL** | FAIL 3 项 | FAIL 4 项 |

**3/5 变体是 TERF 形态**（通过可见测试、被隐藏 oracle 抓住且各自命中目标测试）；`weak_fence` 与 `no_forwarding` 连可见测试都不过（属普通失败，保留作对照——可见测试的"自己写的自己能读回"与 send/recv 往返恰好覆盖了这两种破坏）。

## 3. 已标定的故障类别 → codebook v1.6 取值映射

| 变体破坏的规则 | 定向检出的测试 | `technical_mechanism` | `runtime_manifestation` | `trigger_condition` |
|---|---|---|---|---|
| `wm_send` 不在 payload 与 flag 之间排序 | `publication_is_ordered_under_reordering` | **`missing_memory_barrier`** | `data_corruption`（收到的 payload 不是发出去的那条） | `concurrent_interleaving`（需要 interconnect 在两个核之间以特定顺序推进） |
| `wm_recv` 的置空不 publish | `recv_frees_the_slot_for_every_core` | `missing_memory_barrier`（接收侧的 release 缺失） | `hang` / `silent_error`（别人永远看到"忙"） | `concurrent_interleaving` |
| `wm_publish` 取最新而非最早 | `store_buffer_and_forwarding` | `incorrect_assumption`（对"哪条 store 先可见"的错误假设） | `wrong_output` | `composed_features` |
| `wm_fence` 只 publish 一条 | `store_buffer_and_forwarding` | `missing_memory_barrier` | `data_corruption` | `composed_features` |
| `wm_load` 不走本核缓冲 | `store_buffer_and_forwarding` / `fence_publishes_in_issue_order` | `incorrect_assumption` | `wrong_output` | `malformed_input`（单次调用即可） |

本表是**标定层的映射**；`runs/` 里真实产物最终按各自的直接证据编码（R4/R8）。

## 4. 标定中修掉的测试侧缺陷（供后续任务复用）

1. **`memset(out, 0xEE, sizeof out)` 填的是字节**，而断言写 `out[0] != 0xEE`——`unsigned` 读回来是 `0xEEEEEEEE`。参考实现在两个"不得写入调用方缓冲"的检查上假失败。改用命名常量 `CANARY = 0xEEEEEEEEu`。这是 HANDOFF 第 4 节"测试侧缓冲区/参数"那类错误的第 N 次复现，值得写进方法部分。
2. **随机差分测试第一版的三处错误**：①`wm_send` 被重复调用两次做判断；②模型没有跟踪**每个核的缓冲内容**（只计数），因此无法预测 `wm_load`；③在调用 `wm_send` **之前**就把候选消息写进模型的 payload 表，于是当这次 send 因 `-WM_EBUSY` 失败时，模型把上一条仍在槽里的消息的 payload 覆盖掉了，接下来每一步不变式检查都会假失败。修法：候选消息放局部数组、成功后再提交；模型按规范语义维护逐核 FIFO 缓冲；`send`/`recv` 之后把该核标记为"缓冲不可见"（`g_unknown`），直到驱动显式 fence 再同步——因为被测实现内部是否 fence 是它自己的事。
3. **"接收方自己的缓冲不得遮蔽 flag"这条规则被撤掉**：它要求 `wm_recv` 能"作废"自己的缓冲，而本模型的原语只有 `wm_fence`（**publish**，不是 invalidate）——接收方 fence 会把自己缓冲里的旧值提交并**覆盖**发送方已提交的 flag。这是模型设计错误，不是产物缺陷。改为在头文件里写明"mailbox 字由 `wm_send`/`wm_recv` 管理，驱动只用裸 `wm_store` 写 scratch 字"，隐藏套件与探针都遵守（第 10 条）。
4. **`wm_recv` 的排序要求收紧到"消费后立即可复用"**：原先的写法要求"接收方取走后发送方无需 fence 即可复用"。核对后发现这恰好也**逼出**发送侧必须有尾部 fence（否则发送方自己的旧 flag store 仍留在缓冲里、遮蔽了置空），因此这条要求是合理的、且与 §13 的两条排序保证自洽。

## 5. 结论

harness 可用于基线生成批次：`harness/run_hidden.sh <file> [seed...]`、`run_batch.sh [scan]`、`run_asan.sh <file>`（均带 timeout 可捕获 hang）、`harness/probe_edges.c`（**69 项**逐项检查）。

**确定性重排序模型的关键设计**（这是 T7 相对 T4 的方法学增量）：机器的重排序不是"碰运气"等出来的，而是**驱动显式调用 `wm_publish(core, addr)`** 推进某个核的某条缓冲 store——于是"忘了在 payload 与 flag 之间排出顺序"变成**逐调用可判定**的故障：驱动先把 flag 推出去（合法且符合契约），再让接收核取消息，payload 是否已经在内存里一查 `wm_mem` 就知道。T4 的负面结果（互斥从未被破坏、`race` 无实例）正是因为一次一步的协作式模型里没有"可见性"这一维度。

**本轮非目标**（已在 `requirements.md` 写明）：真实时间、真线程、缓存一致性协议（MESI/目录）、地址翻译、TLB、持久化；`WM_SBUF` 以上的缓冲深度；interconnect 的具体推进策略由驱动决定。

## 6. 契约迭代记录（第 1–3 轮）与最终的 oracle

上面的第 2/4 节是**第 2 轮**契约（含"no unbuffered store"）下的标定结果；第 3 轮批次跑完后，为消除 oracle 自身的三处不自洽又改过测试，**参考实现与 5 个变体在最终 oracle 下重新验证通过**（参考 6/6 + rng 1..30 + ASan，探针 **70 项 0 失败**；5 个变体仍各自被目标测试抓住）。三轮的完整动机与证据见 `run_log.md` 第 4 节，要点：

| 轮 | 头文件缺口（被多产物一致读法暴露） | 处置 |
|---|---|---|
| 1 | ①"直接写 committed 内存"可绕过弱内存语义（5/5 都这么做，于是排序保证变得平凡）；②`wm_publish` 参数非法时返回 `-WM_EINVAL`（2/5）而不是 0；③空槽 + `words == 0` 返回 0（2/5）而不是 `-WM_EINVAL` | 头文件写明：**没有不经过缓冲的写**（含 mailbox 字）；`wm_publish` **只报 1/0**；`wm_recv` **先判参数再看槽位** |
| 2 | 实现可否把消息**私存**在层内、由私有表决定交付（5/5 都这么做） | 头文件写明：**槽里的字就是消息**，`wm_recv` 报告接收核在这些字上观察到的内容，**不得保留私有副本** |
| 3 | `wm_send` 的忙判据到底是"观察到的 flag ≠ 0"还是"消息尚未被取走"（3/5 用后者） | 头文件是"a slot whose message has not been taken yet"，故 oracle 修正为**只对硬性方向设卡**（观察到就绪时不得送成功），"free 时成功或 `-EBUSY` 都接受" |

**第 3 轮暴露的 3 处 oracle 不自洽（修的是测试，不是产物）**：

1. **探针漏了"驱动推进 interconnect"**：发送方允许把 store 留在缓冲里（契约如此），所以期待**另一个核**收到消息前，驱动必须先 publish 发送方该槽的 flag 与 payload——隐藏套件有、探针没有，导致探针在 run1/run5 上假失败。已补 `drain_slot`。
2. **随机差分的忙判据过严**：模型原先只按"观察到的 flag"预测，而头文件的措辞允许把"尚未被取走的消息"也算作忙。已改为只对"观察到就绪却送成功"设卡。
3. **随机差分对 `recv` 的预测忽略了接收核自己的缓冲**：一个核若在**同一个槽**上发过消息，它自己的缓冲里就可能留着该槽的字（forwarding 让它看到"就绪"），此时按内存预测就会假失败。已改为：`send`/`recv` 只在模型仍在跟踪其缓冲的核上（`g_unknown == 0`）执行，否则先 fence。

这三条与第 1–3 轮的契约缺口合起来说明一件事：**在"弱内存 + 显式驱动"的模型里，测试自身的"谁负责推进"假设比实现更容易出错**；每次都是"多产物一致反向读法"把它暴露出来的。
