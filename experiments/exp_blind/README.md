# 盲写普通测试器（oracle-leak 对照）

日期：2026-10-29。目的：检验实验 B 和 A 里“普通测试器能检出”的结论是不是因为测试器作者
已经知道故障。做法是让两个全新上下文的 agent **只凭契约、头文件和 SPEC** 写测试套件，
不接触隐藏套件、产物、变体或任何故障描述；写完先记 hash，再跑参考实现和产物。

## 1. 输入与封存

| 任务 | 输入 | 交付 | SHA-256 |
|---|---|---|---|
| T4 | `contract.md`（kernel）+ `kernel.h` + `SPEC.md` | `t4/blind_test.c`（2112 行，203 项检查） | `6e5e84ae…` |
| T6 | `contract.md`（capability）+ `capability.h` + `SPEC.md` | `t6/blind_test.c`（1786 行，16 项检查 + 2 个随机模型场景） | `aa403729…` |

工作目录是 `/tmp/blind_t4`、`/tmp/blind_t6`，只有上述三个文件；提示禁止读取工作目录之外的
任何东西。两个测试器都在跑任何实现之前复制进本目录并记 hash。

## 2. T6：干净的正结果

| 实现 | 结果 |
|---|---|
| 参考实现 | 16/16 PASS |
| baseline run1/run2/run3/run5（干净） | 16/16 PASS |
| baseline run4（P039） | **FAIL**：`permanence_after_destroy`、`random_model_2` |

`permanence_after_destroy` 在 seed 1..10 上 **10/10** 失败；`random_model_2` 在 seed 4/5 失败。
失败信息是“旧句柄仍能报告 size”，即销毁/撤销后的句柄在槽位复用后复活——P039 的核心语义。

**结论**：盲写测试器在不认识 P039 的情况下，从契约第 8 条（“失效永久性，即使槽位被复用”）
写出了对应检查并稳定检出。**B 的 oracle 泄漏威胁对 T6 基本解除**：强普通测试器能检出不是
因为作者知道故障，而是因为契约把义务写清楚了。

## 3. T4：盲测器没有干净检出 handoff，反而暴露了参考实现和契约的缺陷

| 实现 | 失败检查 |
|---|---|
| 参考实现 | `join_exited_immediate` + 5 项 broadcast/signal |
| CORE 修复后的 5 个产物 | `join_exited_immediate`、`signal_waiter_ready`、`signal_waiter_retried` |
| 5 个完整契约 round-0 产物 | 上述 3 项 + 4/5 个产物上的 destroy/slot-reuse/cond-destroy 差异 |

逐项裁决：

1. **参考实现的 free-lock broadcast 有真 bug**。`t4/bcast_repro.c`（最小复现，`.out` 是输出）：
   三个 waiter 在锁空闲时等待，broadcast 之后 owner 依次是 2,0,1，而契约 §6.10/§6.11 要求
   FIFO（0,1,2）且队首立即取得所有权。5 个 CORE 修复后的产物都通过这三项，只有参考实现失败。
   隐藏套件的 broadcast 场景在 signaller 持有锁时进行，41 项探针也没覆盖 free-lock 分支——
   这是**参考 oracle 的盲区**，也是“ curated suite 会漏”的又一条一手证据。
2. **§6.10 的“转 READY”与所有实现的 BLOCKED 冲突**。参考实现、5 个修复产物、5 个 round-0
   产物都把被 signal 的 waiter 保持为 `K_BLOCKED`（它在等锁）；隐藏套件的
   `test_condvar_wait_signal` 也断言 `K_BLOCKED`。契约文本这里写错了/写松了，需要改成
   “移到锁队列队首；在取得锁之前保持 BLOCKED”。
3. **§14 的步进上下文措辞与 create/destroy/join 的实际约定不一致**。§14 把 create/destroy
   列进“步进之外调用返回 -EINVAL”，但可见测试要求 create 在步进外成功；round-0 产物把
   destroy 也当成需要步进上下文（返回 -1），修复产物和参考实现允许步进外 destroy。
   盲测器的 `lock_destroy_free_ok` 等检查因此只能算“待裁决差异”，不能算已确认的产物故障。
4. `join_exited_immediate`：盲测器在步进外对已退出线程调用 `k_join` 期望 0，所有实现返回
   `-K_EINVAL`。§3 说“已退出立即返回 0”，§14 说阻塞类步进外返回 EINVAL；又一处歧义。

**结论**：T4 的盲测结果**不能**用来支持“盲测器能检出 CORE 的 handoff 故障”；它的 signal 检查
与 §6.10 的文本冲突纠缠，broadcast 检查则撞上参考实现的 bug。它产出的是两个更硬的发现：
参考 oracle 有 free-lock broadcast 盲区；T4 契约文本至少有两处需要修订。

## 4. 对论文的影响

- RQ-B（P039）的“普通强测试器也能检出”可以升级为“**盲写**测试器也能检出”，
  不再依赖测试器作者知道故障。
- A 的普通判定器格子仍然基于“知道义务”的测试器；T4 的盲测是负结果/不确定，不要外推。
- 新增两条 threats/limitations 素材：
  1. 参考实现和隐藏套件会漏（free-lock broadcast），说明“参考通过”不等于“契约合规”；
  2. 契约文本本身可能和 oracle 不一致（§6.10 READY/BLOCKED、§14 步进上下文），
     这正是 CORE 方法要“契约与 oracle 同源”的原因，也是 P014 的同类问题。
- 投稿前建议：修参考实现的 free-lock broadcast、修 §6.10/§14 的措辞、重跑 T4 标定与变体校准。
  在那之前，T4 的“参考 98/98 探针”只能声明为“在该 oracle 的覆盖范围内”。

## 5. 效度与限制

- 每个任务只有一个盲写 agent；结果按案例报告，不外推“盲写测试器平均检出率”。
- 盲写 agent 的隔离是指令级的，没有文件系统权限隔离；测试器 hash 在运行前记录，但没有
  审计 agent 的读取行为。
- 盲写测试器可能写出比“普通开发者”更强或更弱的套件；T6 的 16 项检查比隐藏套件更宽，
  T4 的 203 项检查也远超普通单元测试。它们代表“认真的、只读契约的测试者”，不是中位数。
- 参考实现不是干净的 ground truth（见 free-lock broadcast bug）；T4 的“repaired 全过”
  被用作可信集合，而不是参考实现。

## 6. 复现

```bash
cd experiments/exp_blind
python3 analyze.py          # 重建 T4/T6 矩阵、跑 seed 1..10、写 results_blind.md
# 单独跑：
gcc -std=c11 -O2 -I ../../own_case_capability/task t6/blind_test.c \
    ../../own_case_capability/runs/run4/capability.c -o /tmp/bt6 && /tmp/bt6
```

## 7. 2026-10-29 后续（参考修复与契约澄清）

盲测发现的两件事已经处理：

- 参考实现的 free-lock broadcast 已修复（`own_case_concurrency/CALIBRATION.md` §6）。修复后
  `bcast_repro` 的 owner 顺序为 0,1,2，hidden 6/6、探针 0 失败、ASan clean、
  `t4_stateful.py` 50 seed 0 违规。盲测器在参考上的 3 项 broadcast 失败不再复现。
- 契约 §3/§6.10/§6.11/§14 已澄清（取得锁之前保持 BLOCKED；create/destroy/signal/broadcast
  可在步进外调用；join 步进外 EINVAL）。因此：
  - round-0 产物上 `lock_destroy_free_ok`、`lock_slot_reuse`、`cond_*` 等差异在修订后的
    §14 下是**确认的产物违约**（4/5 产物），不再是“待裁决差异”；
  - 盲测器的 `signal_waiter_ready`、`signal_waiter_retried`、`join_exited_immediate`
    是按**修订前文本**写的，现已过时（实现/隐藏套件采用澄清后的语义），保留为历史记录，
    不再作为产物判定依据。
- 因此 T4 的核心结论不变：盲测器不能干净地检出 CORE 的 condvar 交接故障；但它确实检出了
  4/5 产物在 destroy/步进上下文上的违约，并发现了参考实现的 broadcast 盲区。
