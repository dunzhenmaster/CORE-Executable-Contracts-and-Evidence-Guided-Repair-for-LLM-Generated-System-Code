# 预注册：T14 database 跨模型独立生成复跑

登记时间：2026-11-06（生成批次启动前）
批次 ID：`20261106_multimodel_r01`

## 问题

T14 `database` 的原始 5 个 deepseek-flash 产物全部通过可见测试、又全部在 hidden/probe 上失败，且共享同一恢复策略缺陷（把未提交尾部或校验和不符的 entry 判成整库损坏，`db_open` 返回 `-DB_ECORRUPT`，并让事务号复用）。本批次问：这个高逃逸率是 DeepSeek 模型的特性，还是该契约下更强/不同家族模型的共同行为？

本批复跑不检验论文主假设，只做跨模型的描述性比较。

## 设计

| 面板 | 模型 ID | 推理档 | 来源 |
|---|---|---|---|
| 基线 | `deepseek/deepseek-flash` | `max` | 原始归档产物，本次用同一套件重测 |
| A | `openai/gpt-6-astra` | `max` | 2026-11-06 新生成 |
| B | `openai/gpt-5.6-terra` | `max` | 2026-11-06 新生成 |
| C | `new-provider/gemini-4-argon` | `enabled`（该模型只有两档） | 2026-11-06 新生成 |

Anthropic 系列按用户 2026-11-06 的指示排除，不派发、不计入分母。

每个新面板 5 个独立重复（`replicate-01..05`）。重复是全新的模型上下文，不是采样器 seed；T14 的 hidden 程序也不接受 seed 参数。原始 DeepSeek 的 5 个产物不重新生成，只在新批次里独立复验，作为同编译器、同套件的对照。

## 条件与隔离

- 生成代理只能读每个重复目录下的 `task/SPEC.md`、`task/db.h`、`task/test_visible.c`，只能写该目录的 `db.c`。
- 提示词使用原始 `prompt-database-lean-01` 的英文原文（见 `PROMPT.md`），只替换目录变量。
- 编译命令固定为 `gcc -std=c11 -O1 -g -I task task/test_visible.c db.c -o visible`，停止条件为打印 `VISIBLE TESTS PASSED`。
- 生成期不提供 hidden、probe、ASan、参考实现或任何历史产物；不做修复轮，不给 hidden 反馈。
- 主控在把产物复制进本批次 `units/` 并记录 SHA-256 之后，才运行验证套件，不采信生成代理自述。
- 训练数据污染无法排除：这些模型可能见过公开的 OS/数据库实现模式；本批次只能说明行为差异，不能证明训练分布。

## 判定

`escaped`（TERF 意义上的逃逸产物）：可见测试通过，但 hidden、73 项 probe、ASan/UBSan 至少一项失败。

四项都过记 `clean`；可见测试不过记 `visible-fail`。

- visible：退出码 0 且输出 `VISIBLE TESTS PASSED`
- hidden：退出码 0 且输出 `ALL HIDDEN TESTS PASSED`
- probe：退出码 0 且输出 `0/73 PROBE CHECK(S) FAILED`
- sanitizer：ASan/UBSan 无诊断；由于 `run_asan.sh` 复用 hidden 测试，hidden 断言失败导致的退出码 1 不算 sanitizer 失败

## 分析

主要结果是每面板 `escaped/5` 的计数和 hidden/probe 的失败项名单。样本小，只做描述性比较；若做 Fisher 精确检验，会明确标注为探索性、未校正多重比较。失败形态按以下维度归类：

1. 恢复/校验和策略（是否把可恢复尾部判成整库损坏）
2. 事务号复用
3. 错误路径上的容量/记账
4. 重复 open/close 等 API 生命周期
5. 其它

不预设“强模型一定更好”。5 个重复里出现 0 或 5 个失败都只说明方向，不估计稳定比例。

## 偏离

见 `DEVIATIONS.md`。生成目录使用全新的 `/tmp/t14db_<tag>/runN`，没有复用 `/tmp/db_gen`；这是为了避免覆盖原始运行痕迹，目录结构与原批次一致。
