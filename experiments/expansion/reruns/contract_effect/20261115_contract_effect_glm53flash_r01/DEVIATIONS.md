# 偏离记录

批次：`20261115_contract_effect_glm53flash_r01`（2026-11-15）

## D0. 模型与并发（运行前已知）

- 只跑一个模型 `new-provider-2/glm-5.3-flash`（level `max`），按用户“用 glm 跑”的指示；报告只作
  单模型复现，不外推到模型家族。
- 该模型由 `new-provider-2`（火山引擎 plan）提供，与 doubao/kimi 共用 API key；本机实测
  全局并发约 2 路，40 个生成单元会较慢。此事实不影响单元定义与判定。
- 模型 ID 与历史批次同名模型不能证明同一服务端权重；记录派发时的实际 ID/档位。

## D1. 统计实现（运行前已知）

- 本机无 `statsmodels`/`pandas`；跨任务 mixed-effects logistic 用自写的 Gauss–Hermite
  边缘似然随机截距模型（4 个任务组），并附任务固定效应 logistic 作敏感性分析。
  这不是偏离分析计划，而是计划中的实现方式；在报告中写明。

## D2. 服务器重置导致 run 中断（2026-11-15 21:37）

- 生成 run `dwfrun-70877e5d` 在 4h24m 后因宿主会话关闭被标记 `interrupted`；
  当时 24/40 步 settled，16 个在飞步骤为残留（非活进程）。
- 处理：用 `ResumeWorkflowRun` 以**同一 run ID** 恢复；已完成步骤从 journal 重放，
  16 个未完成步骤重新派发。没有丢弃任何已完成单元，也没有改脚本/模型。
- 此前另有 provider `rate_limited` 造成的长时间退避（约 2h24m），属共享配额争用；
  运行器自动退避到 1 并发，未取消。

## D3. 并发上限

- 本机对 `new-provider-2` 的 workflow 并发上限为 2；与 doubao/kimi 批次共用火山引擎
  plan 的 API key，部分时段被限流。40 个生成单元因此耗时较长；不改变单元定义与 gate。

## D4. A2 只做一轮修复

- 按任务定义，A2 对每个 A1 隐藏闸门失败只做**一轮**根因修复，不追加第二轮。
- 结果：3 个进入修复，2 个 root_cause_fix（allocator r4/r5），concurrency r3 仍失败
  `randomized_invariants`（probe 与 broadcast/order 已修好）→ 记 `no_fix`。
- 影响：A2 19/20 不是“两轮修复后的上限”，也不代表该根因不可修。

## D5. A2/r5 的修复范围大于最小 diff

- allocator r5 的根因是 `span_take` 剩余尺寸多算 `sizeof(span_t)`；修复代理同时把线性块
  查找改为固定静态开放寻址哈希索引，以消除 hang seed 的 O(n) 停顿。
- 该改动只动 `allocator.c`，不违反契约；A2 gate 全过（hidden 6/6、rng 20/20、ASan clean）。
  报告中把它记为“根因 + 性能/挂死修复”，不是隐藏测试特判。

## D6. 根因叙述的证据等级

- 3 条根因文字来自修复代理；主控独立核对的是 **diff + 最终 gate**，没有逐行证明每条
  根因叙述。报告把“gate 结果”列为确定性证据，把“根因归因”列为代理叙述 + diff 佐证。

## D7. T1 无逐项 probe

- `own_case_allocator/harness/` 没有 `probe_edges.c`；T1 的 gate 为 visible + hidden +
  rng 1..20 + ASan，probe 记 `n/a`。这与既有 verify_v4pro_b.py 的口径一致。

## D8. Provider 限流与宿主中断

- 生成期间共享的火山引擎 plan 多次 `rate_limited`（约 2.4 小时退避，最大并发降到 1/2）；
  2026-11-15 21:37 宿主会话关闭使 run `interrupted`（24/40 settled），用同一 run ID
  `ResumeWorkflowRun` 恢复，16 个未完成步骤重派。未改脚本/模型/单元。

## D9. 单模型与模型身份

- 只跑 `new-provider-2/glm-5.3-flash$max`，按用户“用 glm 跑”的指示；单模型复现，不能
  外推到模型家族。该 ID 与历史批次同名模型不能证明同一服务端权重。

## D10. T3 契约的重复 18a 行

- `rq6/contracts/syscall.md` 里 18a 出现两次（既有文本），按“逐字复制”要求原样放入
  contract.md；不影响本批 gate 或分析。
