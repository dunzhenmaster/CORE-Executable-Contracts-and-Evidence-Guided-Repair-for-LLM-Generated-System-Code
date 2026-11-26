# P0-1 分析：契约在修复阶段的效应

配对设计：32 个 baseline（薄 prompt）失败产物，每个都由同一修复模型
（deepseek/deepseek-flash$max）各修一次：r0 只能读实现+头文件+可见测试+EVIDENCE，
rc 额外可以读 contract.md；两臂 EVIDENCE.md 逐字相同且不含契约条款。

## 主结果

| 臂 | 修复后闸门 PASS | 说明 |
|---|---:|---|
| r0（无契约） | 10/32 | |
| rc（有契约） | 25/32 | |

配对：rc 过/r0 不过 b=15；r0 过/rc 不过 c=0；两臂都过 10；都不过 7。
精确 McNemar p = 6.10e-05（c=0，全部不一致对同向）。

## 分任务

| 任务 | 对数 | 两臂都过 | 仅 rc 过 | 两臂都不过 | r0 过率 | rc 过率 | 分任务 McNemar p |
|---|---:|---:|---:|---:|---:|---:|---:|
| allocator | 10 | 2 | 5 | 3 | 2/10 | 7/10 | 0.0625 |
| syscall | 10 | 5 | 5 | 0 | 5/10 | 10/10 | 0.0625 |
| concurrency | 9 | 0 | 5 | 4 | 0/9 | 5/9 | 0.0625 |
| capability | 3 | 3 | 0 | 0 | 3/3 | 3/3 | 1.0000 |

## 分模型

| 模型 | r0 过率 | rc 过率 |
|---|---:|---:|
| v4pro | 6/18 | 14/18 |
| flash | 4/14 | 11/14 |

## 契约改变结局的 15 对（仅 rc 修好）

- flash allocator r1：r0 残留 alignment;edge_cases / probe - / audit align_valid
- flash allocator r2：r0 残留 alignment / probe - / audit align_valid
- flash allocator r4：r0 残留 alignment;realloc_semantics;edge_cases / probe - / audit align_valid;zero_realloc
- flash concurrency r1：r0 残留 condvar_wait_signal / probe - / audit -
- flash concurrency r4：r0 残留 condvar_wait_signal / probe - / audit -
- flash syscall r1：r0 残留 privilege;randomized_invariants / probe limit_below_staged_rejected / audit -
- flash syscall r2：r0 残留 privilege;randomized_invariants / probe limit_below_staged_rejected / audit -
- v4pro allocator r2：r0 残留 edge_cases / probe - / audit align_invalid_word;zero_malloc;zero_realloc
- v4pro allocator r3：r0 残留 - / probe - / audit align_invalid_word
- v4pro concurrency r2：r0 残留 basic_mutual_exclusion;condvar_wait_signal / probe - / audit -
- v4pro concurrency r4：r0 残留 condvar_wait_signal / probe - / audit -
- v4pro concurrency r5：r0 残留 condvar_wait_signal / probe - / audit -
- v4pro syscall r1：r0 残留 privilege;randomized_invariants / probe limit_below_staged_rejected / audit -
- v4pro syscall r2：r0 残留 privilege;randomized_invariants / probe limit_below_staged_rejected / audit -
- v4pro syscall r4：r0 残留 privilege;randomized_invariants / probe limit_below_staged_rejected / audit -

## 两臂都失败的 7 对

- flash allocator r5：r0 hidden=[alignment] probe=[]；rc hidden=[edge_cases] probe=[]
- flash concurrency r3：r0 hidden=[condvar_wait_signal] probe=[]；rc hidden=[condvar_broadcast_and_order] probe=[cond_signal_wakes_only_one;cond_broadcast_wakes_the_rest;cond_wakeup_order_is_fifo]
- flash concurrency r5：r0 hidden=[condvar_wait_signal] probe=[]；rc hidden=[condvar_broadcast_and_order] probe=[cond_signal_wakes_only_one;cond_broadcast_wakes_the_rest;cond_wakeup_order_is_fifo]
- v4pro allocator r1：r0 hidden=[realloc_semantics] probe=[]；rc hidden=[edge_cases] probe=[]
- v4pro allocator r5：两臂都只剩封存审计 `realloc_atomic` 一项（hidden 过、20/20 seed 干净）
- v4pro concurrency r1：r0 hidden=[condvar_wait_signal;randomized_invariants] probe=[cond_waiter_needs_no_owner_violation;cond_waiter_owns_lock_on_return]；rc hidden=[condvar_broadcast_and_order] probe=[cond_signal_wakes_only_one;cond_broadcast_wakes_the_rest;cond_wakeup_order_is_fifo]
- v4pro concurrency r3：r0 hidden=[condvar_wait_signal] probe=[]；rc hidden=[randomized_invariants] probe=[]

## 解读

1. **契约在修复阶段的效应是强且单向的**：32 对里 15 对靠契约修好、0 对靠契约修坏（p≈6e-5）。
   结合 exp_a 的“修复循环是主效应”，现在的完整图景是：契约+证据驱动的修复流水线里，
   契约是修复率的因果因素，而不是只看生成期。
2. 分任务效应集中在 syscall（5/10→10/10）与 concurrency（0/9→5/9）：syscall 的差异主要是
   精确错误码（limit<staged 应 -SYS_EINVAL，无契约的多个修复猜成 -SYS_ENOSPC）与特权检查次序；
   concurrency 的差异是唤醒/移交语义（signal 后保持 BLOCKED、broadcast 只移交队首等），
   这些规则只写在 contract.md，EVIDENCE 只给了失败检查名，无契约的修复几乎无法逆向。
3. allocator 的 rc 也占优（2/10→7/10），但仍有 3 对两臂都失败——失败集更深（多个审计项+seed 崩溃），
   一轮修复的预算内两臂都清不完。
4. capability 3/3 两臂都过：这三个基线失败（错误码、撤销级联、句柄编码）能从 EVIDENCE+头文件直接推断，
   契约没有额外信息量（天花板效应）。
5. 无反向对（c=0）也排除了“读契约反而带偏”的可能。

## 限制

- 修复模型单一（deepseek/deepseek-flash$max）、单轮；n=32 对；任务是 4 个而非独立样本，
  合并解释时按任务分层（分任务表已给出），未做跨任务合并检验。
- EVIDENCE.md 由主控从基线闸门输出生成，质量随任务而异（allocator 的证据含审计项名，
  concurrency 只有 hidden 名+probe 名），这本身就是“证据质量”变量，未被本设计分离。
- 结果支持“契约提高修复率”，不能区分“契约写明了规则”与“契约给修复代理省了试错轮次”两种机制。