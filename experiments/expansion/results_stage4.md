# 24 次修复实验（S1 报告 vs S2 报告+证书）

队列 = T1 6 个 baseline 产物（run2–run7，exp_c 已做）+ T4 5 个完整契约 round-0 产物
（`exp_a/t4_round0`）+ T6 的 P039 载体（run4）；每个产物两臂（S1 标准失败报告；
S2 同报告 + 证书/可重放复现器）= **24 次修复**。同一模型 deepseek-flash，同一提示框架。

终审：T1 用 `exp_c/audit`（18 项，已封存）；T4 用 `t4_stateful.py`（200 随机场景，
已封存）；T6 用 `exp_blind/t6/blind_test.c`（16 项 + 2 随机场景，已封存）。
另外所有产物都跑 hidden 默认 + seed 1..20、探针、ASan；T4/T6 另跑 held-out seed 21..40。

## 结果

| 队列 | S1 | S2 |
|---|---|---|
| T1（6 产物，exp_c） | 5/6（run5 no_fix） | 6/6 |
| T4（5 产物） | 5/5 | 5/5（run2 需要第二轮） |
| T6（1 产物） | 1/1 | 1/1 |
| **第一轮后** | **11/12** | **11/12** |
| **按协议（S2 允许 2 轮）最终** | 11/12 | **12/12** |

- 第一轮：S1 的失败是 T1/run5（把 `realloc(NULL,n)` 误判成零尺寸问题，没改 grow 路径）；
  S2 的失败是 T4/run2（修好了 destroy 与 signal 状态，但 broadcast 仍只唤醒一个等待者）。
  配对 b=1（T1/run5 S1 fail→S2 pass）、c=1（T4/run2 S1 pass→S2 fail），精确 McNemar
  **p=1.0**。没有“证书普遍更好”的证据。
- 第二轮：T4/run2/S2 的根因是 `k_lock_acquire` 在重试时把 `WT_COND` 待完成状态清掉，
  broadcast 唤醒后 waiter 误走“首次等待”分支并重新阻塞。修复后 hidden 6/6、20/20、
  held-out 40/40、探针 0、ASan clean。
- T4/run2/S2 的第一轮产物**通过了 T4 审计**（t4_stateful 只查 handoff），但 hidden 报
  `condvar_broadcast_and_order`、探针 3 项失败。这是“审计通过 ≠ 契约合规”的直接证据：
  审计的覆盖范围必须和报告/契约的义务对齐；多视角（hidden+探针）在这里抓到了审计漏掉的回归。
- T6 的两臂都过 hidden + blind audit（`permanence_after_destroy` 等 16 项）；T1 的 S2
  6/6 且审计 18/18，S1/run5 17/18（残留 `realloc_preserve`，修复前也失败，不是回归）。

## 解读

1. 证书的价值仍然只在**状态依赖的定位**：T1/run5 是唯一被 S2 救回的案例（S1 误判为
   零尺寸问题；S2 拿到 `malloc(64)→grow→shrink→realloc(NULL,64)` 的序列后修对）。
2. 证书**不能防止**第一轮的遗漏：T4/run2 的 S2 第一轮仍漏 broadcast；第二轮才修好。
   所以不能写“证书让修复率从 5/6 提到 6/6”。
3. 独立审计必须覆盖义务：T4 审计只查 handoff，漏了 broadcast；hidden + 探针才是这一轮
   的判据。这与 RQ6 的“探针不改变 artifact 级判定、但提供定位”一致。
4. 协议不对称：S2 允许 2 轮、S1 只 1 轮；因此“最终 11/12 vs 12/12”不能解读为证书的净效应。
   公平的比较是第一轮 11/12 vs 11/12（p=1.0）。

## 效度与限制

- n=12 产物、2 臂；T1 的 12 次来自 exp_c（2026-10-29），T4/T6 的 12 次是本次新跑；
  同一模型但不同日期/批次，可能含批次效应。
- T4 的 5 个 round-0 产物生成于修订前的 T4 契约；本次修复用修订后的契约与证书，
  hidden 判定不受影响（失败仍在 condvar/destroy），但 destroy 的步进上下文要求在修订后
  才明确。
- S2 的证书作者（主控）知道故障；T4 证书的 certgen/repro 是独立驱动，不含隐藏套件。
- T4 审计 `t4_stateful.py` 是主控写的，覆盖 handoff 不覆盖 broadcast/destroy；
  这一覆盖缺口已作为结果报告，不是掩盖。
- 所有行为判定由主控复跑；不采信 agent 自述。

## 文件

`results_stage4.csv`（逐产物/臂的 visible/hidden/seed/probe/ASan/audit）、
`stage4_final/`（12 个修复后的产物 + hash）、`/tmp/exp_full/stage4_repair` 的原始目录
（含 S1/S2 证据与证书）。T1 的原始结果在 `exp_c/results_c.md`。

## 附：S1 第二轮补跑（2026-11-15，P0-2 结果）

为消除"轮数不对称"，给 S1 的 T1/run5 补了与 S2 协议相同的第二轮（同一修复
提示框架、同格式第二轮证据 `EVIDENCE_ROUND2.md`、无证书；修复模型
`deepseek/deepseek-flash$max`，见 `reruns/p0/DEVIATIONS.md`）。结果：**失败项
不变**——hidden `realloc_semantics: realloc(NULL,n) failed`、审计
`realloc_preserve`、50/50 seed 全部失败；无回归、ASan/UBSan 无诊断。

第二轮代理把根因定位到 realloc 增长分支"合并空闲邻居后失败不回滚"，并重写了
该路径；但真实缺口在别处：hidden 序列 `malloc(64) → realloc(,128) → realloc(,32)
→ realloc(NULL,64)` 里，shrink 到 32 后释放的余量没有还给空闲池，后续 64 字节
分配拿不到块。可见测试不覆盖该序列，所以代理自报 `VISIBLE TESTS PASSED` 与
"新代码全通过"只是它自己构造的复现。

结论修正：**给 S1 同样的第二轮机会后仍是 11/12**，S2 的 12/12 不是轮数造成的。
T1/run5 仍是唯一一个证书改变结局的单元（S2 凭证书序列首轮修对；S1 无证书两轮
未修对）。证书的净效应仍只能描述为"状态依赖定位"，n=12 不足以估计率差；但
此前"协议不对称不能当证书净效应"的顾虑已解除——对称化后方向不变。

证据：`experiments/expansion/reruns/p0/round2_s1_t1run5/`（round-1 与 round-2
产物、闸门日志、两轮 EVIDENCE）。
