# P0-2：S1 的 T1/run5 第二轮补跑 — 结果

## 问题

stage4 的 24 次修复实验里 S2 允许两轮、S1 只一轮，导致"最终 11/12 vs 12/12"
不能解读为证书效应。本实验给 S1 的 T1/run5 补上同样一次第二轮。

## 协议

- 工作区：`workspace/`（从 `exp_c/runs/s1/run5/` 复制，原件未动）。
- 第二轮证据 `EVIDENCE_ROUND2.md` 由主控在复跑 round-1 产物后生成（hidden
  `realloc_semantics`、审计 `realloc_preserve`、50/50 seed、无 sanitizer 诊断）。
- 修复提示与 S1 原协议一致（允许读 impl/hdr/test_visible.c/contract.md/EVIDENCE），
  只额外允许 `EVIDENCE_ROUND2.md`；修复模型 `deepseek/deepseek-flash$max`。
- 单次尝试，与 S2 的 T4/run2 第二轮对称。

## 结果

| 检查 | round-1（8581bd50…） | round-2（8c458074…） |
|---|---|---|
| visible | PASS | PASS |
| hidden 默认 | FAIL `realloc_semantics: realloc(NULL, n) failed` | 同左，不变 |
| seeds 1..50 | 0/50 clean | 0/50 clean，不变 |
| 封存审计 18 项 | 17/18（`realloc_preserve`） | 17/18，不变 |
| ASan/UBSan | 无诊断 | 无诊断 |

第二轮修复**没有改变任何闸门结果**；无回归。

## 第二轮代理做了什么（自述，主控未采信）

把 realloc 的增长分支重写为 `grow_in_place`（"只读规划、满足才提交合并"），
声称修复了"增长失败时吞并空闲邻居不回滚"。其自建复现通过、可见测试通过，
但 hidden 序列 `malloc(64) → realloc(,128) → realloc(,32) → realloc(NULL,64)`
里，shrink 到 32 后释放的余量没有还给空闲池，64 字节分配仍拿不到块——真实
缺口在 shrink 分支，代理定位错了分支。

## 结论

- 给 S1 同样的第二轮机会后，S1 仍为 **11/12**；S2 的 12/12 不是轮数造成的。
- T1/run5 是唯一"证书改变结局"的单元：S2 凭证书序列首轮修对；S1（有契约、
  无证书）两轮都未修对。
- 此前"协议不对称，不能当证书净效应"的顾虑已解除：对称化后方向不变。
- 证书净效应仍只能描述为"状态依赖定位"；n=12 不足以估计率差。

已追加到 `experiments/expansion/results_stage4.md` 附节。
