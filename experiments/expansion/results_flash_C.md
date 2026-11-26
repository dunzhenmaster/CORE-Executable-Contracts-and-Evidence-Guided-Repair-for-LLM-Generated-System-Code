# 阶段 3：flash 的 T1/T2/T5/T7（含 CORE 修复）

- 40 个生成单元（4 任务 × 2 臂 × 5 run），会话模型 deepseek-flash，Agent 并行；全部报告可见通过，
  主控逐个复跑 hidden 默认 + seed 1..20、探针、ASan。产物冻结在 `flash_stage3_frozen/`，
  修复后的 final 在 `flash_stage3_final/`。
- T4 的 flash 单元沿用 RQ6（阶段 3 没有重跑 concurrency）；下面 7 任务合计把它并入。

## 本批 round 0

| task | baseline | CORE (round 0) | CORE final |
|---|---|---|---|
| allocator | 0/5 | 3/5 | 5/5 |
| scheduler | 0/5 | 5/5 | 5/5 |
| devdrv | 5/5 | 5/5 | 5/5 |
| wmem | 4/5 | 5/5 | 5/5 |

- allocator/CORE/run3：`alignment`、`overlap_and_content`、`aligned_lifecycle` 均报
  “overlapping usable ranges”；根因是 `allocator_aligned_alloc` 扫描物理块链时不检查
  `b->used`，把活块当作空闲块切分。修复：跳过已用块；hidden 6/6、20/20、ASan clean。
- allocator/CORE/run5：`alignment` “aligned_alloc returned NULL”、`overlap_and_content`
  内容损坏、`free_and_coalesce` 全合并失败；根因是 `carve()` 的 `alloc_total` 从 `p` 而不是
  `a` 起算（多算一次 gap），且把尾部空闲块的后继算错，破坏 `prev_size` 链。修复后全过。

## flash 7 任务合计（含 RQ6 的 T3/T4/T6）

| task | baseline | CORE round 0 | CORE final |
|---|---|---|---|
| allocator | 0/5 | 3/5 | 5/5 |
| scheduler | 0/5 | 5/5 | 5/5 |
| syscall | 0/5 | 5/5 | 5/5 |
| concurrency | 1/5 | 0/5 | 5/5 |
| devdrv | 5/5 | 5/5 | 5/5 |
| capability | 5/5 | 4/5 | 5/5 |
| wmem | 4/5 | 5/5 | 5/5 |
| **合计** | **15/35** | **27/35** | **35/35** |

- round 0：b=14、c=2，精确 McNemar **p=0.0042**。
- final：baseline 15/35 vs CORE **35/35**，b=20、c=0，精确 McNemar **p=1.9e-6**（判断项）。
- T5 两臂都 5/5（该任务在 flash 下没有 TERF）；T6 的 baseline 5/5，是唯一 baseline 饱和的任务。

## 与 v4-pro 的对照

| 指标 | flash | v4-pro |
|---|---|---|
| baseline | 15/35 | 10/35 |
| CORE round 0 | 27/35 | 31/35 |
| CORE final | 35/35 | 35/35 |
| round-0 McNemar | b=14,c=2, p=0.0042 | b=23,c=2, p=1.94e-5 |

两模型的 CORE final 都是 35/35；baseline 的强弱和 round-0 的收益不同（flash 基线更强，
v4-pro 的契约臂增益更大）。任务 × 模型有明显交互，单格 n=5，只作描述。

## 未覆盖

- 24 次修复的 S1/S2 证据实验与三个封存审计（T1/T4/T6）。
- 新 case 的 codebook 编码与双编码；hang/SEGV 的最小复现器。
