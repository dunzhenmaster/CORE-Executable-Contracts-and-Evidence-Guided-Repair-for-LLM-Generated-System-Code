# 2 模型 × 7 任务生成矩阵（140 单元）

| task | v4-pro baseline | v4-pro CORE r0 | v4-pro final | flash baseline | flash CORE r0 | flash final |
|---|---|---|---|---|---|---|
| allocator | 0/5 | 5/5 | 5/5 | 0/5 | 3/5 | 5/5 |
| scheduler | 0/5 | 5/5 | 5/5 | 0/5 | 5/5 | 5/5 |
| syscall | 0/5 | 4/5 | 5/5 | 0/5 | 5/5 | 5/5 |
| concurrency | 0/5 | 4/5 | 5/5 | 1/5 | 0/5 | 5/5 |
| devdrv | 4/5 | 5/5 | 5/5 | 5/5 | 5/5 | 5/5 |
| capability | 2/5 | 4/5 | 5/5 | 5/5 | 4/5 | 5/5 |
| wmem | 4/5 | 4/5 | 5/5 | 4/5 | 5/5 | 5/5 |
| **合计** | **10/35** | **31/35** | **35/35** | **15/35** | **27/35** | **35/35** |

- v4-pro：round 0 b=23,c=2,p=1.94e-5；final b=25,c=0,p=5.96e-8。
- flash：round 0 b=14,c=2,p=0.0042；final b=20,c=0,p=1.9e-6。
- 两模型 × 7 任务的 140 个生成单元已全部完成并复验；CORE final 均 35/35。
- 生成单元的 CORE final 只对 round-0 失败做修复（v4-pro 4 条、flash 2 条 + RQ6 6 条）；
  这是流水线的一部分，不等同于下面 24 次 S1/S2 修复实验。
