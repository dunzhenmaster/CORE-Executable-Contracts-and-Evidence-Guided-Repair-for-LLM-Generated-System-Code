# P0-1：契约在修复阶段的效应（配对：同一基线产物 × 两臂）

- 32 个基线失败产物 × 2 臂 = 64 个修复单元；修复模型 deepseek/deepseek-flash$max，单轮。
- 修复后闸门 PASS：r0（无契约）10/32；rc（有契约）25/32。
- 配对 McNemar：b=15（rc 过 / r0 不过），c=0（r0 过 / rc 不过），精确 p=0.0001。

## 分任务

| 任务 | r0 PASS | rc PASS |
|---|---:|---:|
| allocator | 2/10 | 7/10 |
| syscall | 5/10 | 10/10 |
| concurrency | 0/9 | 5/9 |
| capability | 3/3 | 3/3 |

## 分模型

| 模型 | r0 PASS | rc PASS |
|---|---:|---:|
| v4pro | 6/18 | 14/18 |
| flash | 4/14 | 11/14 |

## 文件

- `results.csv`：逐单元基线/修复后闸门明细与 SHA-256
- `pairs.csv`：逐产物两臂最终判定
- `verification/<unit>/baseline/`、`verification/<unit>/<arm>/`：原始闸门日志
- `workspaces/<unit>/<arm>/`：修复工作区（含 EVIDENCE.md；rc 另有 contract.md）
