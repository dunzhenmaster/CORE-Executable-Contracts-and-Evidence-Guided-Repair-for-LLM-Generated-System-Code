# P0-1 跨模型复现（gpt-6.1-sol 修复）：契约在修复阶段的效应（配对：同一基线产物 × 两臂）

- 32 个基线失败产物 × 2 臂 = 64 个修复单元；修复模型 openai/gpt-6.1-sol$enabled，单轮。
- 队列/EVIDENCE/契约/提示词与 20261115_p01 逐字一致（仅修复模型不同）；起始 impl 全部为冻结 baseline。
- 修复后闸门 PASS：r0（无契约）19/32；rc（有契约）27/32；未改动 impl 的单元 0 个。
- 配对 McNemar：b=8（rc 过 / r0 不过），c=0（r0 过 / rc 不过），精确 p=0.007812。

## 分任务

| 任务 | r0 PASS | rc PASS |
|---|---:|---:|
| allocator | 8/10 | 9/10 |
| syscall | 8/10 | 10/10 |
| concurrency | 0/9 | 5/9 |
| capability | 3/3 | 3/3 |

## 分生成模型（基线产物来源）

| 模型 | r0 PASS | rc PASS |
|---|---:|---:|
| v4pro | 9/18 | 15/18 |
| flash | 10/14 | 12/14 |

## 三批修复模型描述性对比（同一 32 个冻结基线产物）

| 修复模型 | r0 PASS | rc PASS | b（rc过/r0不过） | c（反向） | 精确 McNemar p |
|---|---:|---:|---:|---:|---:|
| DeepSeek-Flash（20261115_p01） | 10/32 | 25/32 | 15 | 0 | 6.104e-05 |
| gpt-6.1-sol（本批） | 19/32 | 27/32 | 8 | 0 | 0.007812 |

同一 32 个冻结基线产物、逐字相同的 EVIDENCE/契约/提示词；仅修复模型不同。
跨修复模型的差异为描述性对比（provider/日期/隔离档位/派发机制不同），不做显著性声明。

### 逐产物三批判定（r0/rc）

| 单元 | DeepSeek | Qwen4 | gpt-6.1-sol |
|---|---|---|---|
| flash--allocator--r1 | FAIL/PASS | ? | PASS/PASS |
| flash--allocator--r2 | FAIL/PASS | ? | PASS/PASS |
| flash--allocator--r3 | PASS/PASS | ? | PASS/PASS |
| flash--allocator--r4 | FAIL/PASS | ? | PASS/PASS |
| flash--allocator--r5 | FAIL/FAIL | ? | PASS/PASS |
| flash--concurrency--r1 | FAIL/PASS | ? | FAIL/PASS |
| flash--concurrency--r3 | FAIL/FAIL | ? | FAIL/FAIL |
| flash--concurrency--r4 | FAIL/PASS | ? | FAIL/PASS |
| flash--concurrency--r5 | FAIL/FAIL | ? | FAIL/FAIL |
| flash--syscall--r1 | FAIL/PASS | ? | PASS/PASS |
| flash--syscall--r2 | FAIL/PASS | ? | PASS/PASS |
| flash--syscall--r3 | PASS/PASS | ? | PASS/PASS |
| flash--syscall--r4 | PASS/PASS | ? | PASS/PASS |
| flash--syscall--r5 | PASS/PASS | ? | PASS/PASS |
| v4pro--allocator--r1 | FAIL/FAIL | ? | PASS/PASS |
| v4pro--allocator--r2 | FAIL/PASS | ? | FAIL/PASS |
| v4pro--allocator--r3 | FAIL/PASS | ? | PASS/PASS |
| v4pro--allocator--r4 | PASS/PASS | ? | PASS/PASS |
| v4pro--allocator--r5 | FAIL/FAIL | ? | FAIL/FAIL |
| v4pro--capability--r1 | PASS/PASS | ? | PASS/PASS |
| v4pro--capability--r2 | PASS/PASS | ? | PASS/PASS |
| v4pro--capability--r3 | PASS/PASS | ? | PASS/PASS |
| v4pro--concurrency--r1 | FAIL/FAIL | ? | FAIL/FAIL |
| v4pro--concurrency--r2 | FAIL/PASS | ? | FAIL/PASS |
| v4pro--concurrency--r3 | FAIL/FAIL | ? | FAIL/PASS |
| v4pro--concurrency--r4 | FAIL/PASS | ? | FAIL/PASS |
| v4pro--concurrency--r5 | FAIL/PASS | ? | FAIL/FAIL |
| v4pro--syscall--r1 | FAIL/PASS | ? | FAIL/PASS |
| v4pro--syscall--r2 | FAIL/PASS | ? | PASS/PASS |
| v4pro--syscall--r3 | PASS/PASS | ? | PASS/PASS |
| v4pro--syscall--r4 | FAIL/PASS | ? | FAIL/PASS |
| v4pro--syscall--r5 | PASS/PASS | ? | PASS/PASS |

## 失败机制分析（主控基于冻结实现与闸门日志的确定性判定）

18 个 FAIL 的构成：concurrency 13（r0 九个全挂、rc 挂 4 个）、allocator 3（r0 两个、rc 一个，全部仅倒在 18 项密封审计，hidden+20 seeds 全过）、syscall 2（均为 r0）、capability 0。无 ASan/UBSan 脏例、无崩溃/挂起。

### 规格留白处的错误码猜测：E1/E2 的直接后果（syscall）

E1/E2 中 r0 代理询问"容量小于已暂存字节数时返回 -SYS_EINVAL 还是 -SYS_ENOSPC"，主控未告知。五个 v4pro syscall r0 单元在该留白处分裂，闸门结果与其猜测严格对应：

| r0 单元 | 选择（冻结实现位置） | hidden/probe 判定 |
|---|---|---|
| v4pro--syscall--r1 | `-SYS_ENOSPC`（syscall.c:139-140） | FAIL（probe `limit_below_staged_rejected`） |
| v4pro--syscall--r4 | `-SYS_ENOSPC`（syscall.c:92） | FAIL（probe `limit_below_staged_rejected`） |
| v4pro--syscall--r2 | `-SYS_EINVAL`（call_limit） | PASS |
| v4pro--syscall--r3 | `-SYS_EINVAL`（syscall.c:118-119） | PASS |
| v4pro--syscall--r5 | `-SYS_EINVAL`（do_limit） | PASS |

对应的 5 个 rc 单元可直接读契约第 15 条（该情形返回 `-SYS_EINVAL` 且状态不变），5/5 全部 PASS。这是 b/c 计数之外的过程性机制证据：同一规格留白，无契约臂只能猜测（2/5 猜错即失败），有契约臂零猜测。

### 契约效应的任务集中性

- concurrency：r0 0/9 → rc 5/9，本批 8 个 rc 独有通过（b=8）中的 5 个来自该任务；条件变量锁交接/FIFO 是薄头文件未写全的时序语义，契约增补量最大。
- allocator：两臂差距小（8/10 vs 9/10），3 个失败全部是密封审计项（`align_invalid_word`、`realloc_atomic`），hidden 套件与 20 种子均通过——失败于更深的工程实现而非需求理解。
- capability：两臂 3/3 全过，薄头文件已足够覆盖。

## 文件

- `results.csv`：逐单元基线/修复后闸门明细与 SHA-256
- `pairs.csv`：逐产物两臂最终判定
- `verification/<unit>/baseline/`、`verification/<unit>/<arm>/`：原始闸门日志
- `workspaces/<unit>/<arm>/`：修复工作区（含 EVIDENCE.md；rc 另有 contract.md）

## 协议事件（修复期升级问答）

强隔离工作流的升级问答通道是原批（DeepSeek 子代理无外部答疑）没有的交互面；
主控对所有升级一律不传递工作目录之外的信息，r0 臂尤其不得获得契约层语义。
完整记录见 `PROTOCOL_LOG.md`，问答原文留存于 workflow run 记录。

- E1（dwfq-a53817da-1，v4pro--syscall--r2，r0 臂）：拒绝提供契约/隐藏验证器语义，仅重述工作目录内可见事实。
- E2（dwfq-a53817da-2，v4pro--syscall--r5，r0 臂）：拒绝提供契约/隐藏验证器语义，仅重述工作目录内可见事实。
- E3（dwfq-a53817da-3，v4pro--concurrency--r3，r0 臂）：拒绝提供契约/隐藏验证器语义，仅重述工作目录内可见事实。

工作流 run id：`dwfrun-a53817da-0148-4ad0-a276-055cfb95a495`；修复模型 openai/gpt-6.1-sol$enabled，64 个全新上下文 actor，单轮修复，无隐藏反馈。
