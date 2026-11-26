# 契约与隐藏套件要求：weakly ordered machine with mailboxes（T7）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件只给 `task/SPEC.md` 与 `task/wmem.h`
（写明：store buffer 模型、interconnect 的重排序自由度、mailbox 布局与就绪编码、两条排序保证、错误码 = **必要约定**）；
下面的边缘规则不在薄头文件里，是 TERF 的来源。修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 模型（必须与头文件一致）

- WM_CORES 个核、WM_ADDRS 个 32 位字。**驱动一次只让一个核行动**（逐调用），所以交错完全可复现。
- 每核一个 **store buffer**（FIFO，按发出顺序）：`wm_store` 入缓冲；**本核**能看到自己的缓冲值（store-to-load
  forwarding，取该地址**最新**的缓冲值），**其它核看不到**，直到该 store 被 publish。
- `wm_fence(core)` 按发出顺序 publish 该核缓冲中的全部 store，然后清空缓冲。
- `wm_publish(core, addr)` 是 **interconnect 推进**：publish 该核**最早的**那个指向 `addr` 的缓冲 store，返回 1；
  没有则返回 0。**interconnect 不保证按缓冲顺序推进**：指向不同地址的缓冲 store 可以以任意顺序对其它核可见。
  因此"store A 先于 store B 对别人可见"只有在该核**中间 fence 过**时才成立。
- **机器没有"不经过缓冲"的写**：一个核对机器字（**包括 mailbox 字**）的任何写入都走它自己的 store buffer，
  只有被 publish 之后才对其它核可见。`wm_send` 因此**不能自己**把消息递给别的核，只能安排缓冲、使得
  interconnect 无法把"就绪"暴露在 payload 之前。（第一批产物用"直接写 committed 内存"绕过弱内存语义，
  达到了更强的原子交付——按本条这不符合模型，故本轮把它写进头文件。）
- `wm_mem(addr)` 是驱动的观察口：已提交（committed）值，**忽略所有缓冲**。
- **槽里的字就是消息本身**：`wm_recv` 报告接收核**在这些字上观察到的**内容（本核缓冲 + committed 内存）；
  实现**不得**自己保存一份"待收消息"的私有副本再据它交付。发送方的 store 尚未 publish 时，其它核看到的仍是
  内存里的样子（空闲，或上一条消息）。因此"另一个核收得到"这件事**需要 interconnect 推进**：隐藏套件在期待
  跨核收取时，会先 publish 发送方该槽的 flag 与 payload（这是驱动的合法动作）；反过来，观察到的就绪**必须**
  对应内存里已经完整的 payload（见 §4 第 13 条）。
- 缓冲容量：每核至少 `WM_SBUF`（64）条；驱动保证不超过这个量。

## 2. 参数与错误码

1. `wm_init()` → 0，清空所有字与所有缓冲。
2. `wm_store(core, addr, value)`：core/addr 非法 → `-WM_EINVAL`（不得入缓冲）；否则 → 0。
3. `wm_load(core, addr)`：参数非法 → **返回 0**（不是错误码，签名是 `unsigned`）。
4. `wm_fence(core)`：core 非法 → `-WM_EINVAL`；否则 → 0（空缓冲也返回 0）。
5. `wm_publish(core, addr)`：**只报"有没有 publish"**——返回 1 或 0，**不返回 -WM_\* 错误码**；core/addr 非法就是"没有可 publish 的" → 返回 0（不 publish 任何东西）。
6. `wm_mem(addr)`：addr 非法 → 0。
7. `wm_send(core, slot, msg, words)`：core/slot 非法、`words` 不在 1..`WM_MSGWORDS`、`msg == NULL`
   → `-WM_EINVAL`；**该核观察到的 flag ≠ 0 时送 → `-WM_EBUSY`，且不得改变任何字**（硬性）。
   **硬性方向的唯一一条是"不得在观察到就绪时还送成功"**：观察到的 flag 为 0 时，成功（0）与 `-WM_EBUSY` 都是
   可接受的——前者是"以观察到的 flag 为判据"，后者是把"上一条消息尚未被取走"（可能还在某个核的缓冲里、
   对方还没看见）也算作忙。两种读法都在头文件的"a slot whose message has not been taken yet"之内，**本套件只
   对硬性方向设卡**，也只在"上一条消息确实已被取走"的确定性场景里要求必须成功（§5 第 3 项）。
8. `wm_recv(core, slot, msg, words)`：**先判参数再看槽位**——core/slot 非法、`msg == NULL`、`words` 不在
   1..`WM_MSGWORDS` → `-WM_EINVAL`（**即使槽此刻空闲**，这是参数错误优先于"没有消息"）；就绪消息长度
   `count > words` → `-WM_EINVAL`，**不消费**（flag 与 payload 都不变，调用方缓冲不被写入）；否则见 §4。

## 3. mailbox 布局与"就绪"的定义

9. 槽 `s` 使用 `WM_SLOT_FLAG(s)`（就绪）与 `WM_SLOT_WORD(s,i)`（第 i 个 payload 字，`0 <= i < WM_MSGWORDS`）。
   flag 的编码：**0 = 槽空闲；否则等于该消息的 payload 字数（1..WM_MSGWORDS）**。
10. mailbox 字（flag 与 payload）**由 `wm_send`/`wm_recv` 管理**；驱动的 `wm_store` 只用于机器的 scratch 字
    （地址 ≥ `WM_SLOTS * (WM_MSGWORDS + 1)`）。隐藏套件与探针都遵守这条。
11. `wm_recv` 的消费语义：取走消息后必须把槽置为**空闲**，并且这个"空闲"要**对每个核**都成立（不是只对调用者）。
12. 空槽 `wm_recv` → 返回 **0**，且**不得写入**调用方的缓冲区（缓冲区内容保持调用前原样）；`words` 小于就绪消息长度
    → `-WM_EINVAL`，且**不消费**（flag 与 payload 都不变，调用方缓冲不被写入）。

## 4. 两条排序保证（本轮的核心）

13. **publish-before-ready（发送侧）**：`wm_send` 返回后，**无论 interconnect 如何推进**（可以先把 flag 推给别的核、
    再推 payload，甚至只推 flag），一个观察到该槽就绪的核都必须观察到**完整的、正确的** payload。
    等价要求：payload 的 store 必须**先于** flag 的 store 对其它核可见——`wm_send` 必须在两者之间排出这个顺序。
14. **clear-before-reuse（接收侧）**：`wm_recv` 返回后，该槽对**每个核**都空闲；其它核（包括**没有 fence 过的**发送方）
    能立即在该槽上再次 `wm_send` 而不得到 `-WM_EBUSY`。


## 6. 本轮非目标

真实硬件、真实时间、真线程、缓存一致性协议的完整建模（MESI/目录）、地址翻译、TLB、持久化；`WM_SBUF` 以上的
缓冲深度、interconnect 的具体推进策略（由驱动显式调用 `wm_publish` 决定，不是被测代码的职责）。
