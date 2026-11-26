# T8 bootloader：标定

日期：2026-10-31。任务：minimal image loader（`boot.h`），域 `bootloader`。

## 参考实现

- `reference/boot.c`：先完成全部校验（头部/表 → 段范围 → 两两重叠 → 入口），再复制数据、
  清零 BSS；错误码与错误优先级按 `harness/requirements.md`。
- 标定：可见测试 PASS；隐藏 7/7；探针 40/40；ASan/UBSan clean。

## 单点破坏变体

| 变体 | 破坏的规则 | 可见 | 隐藏失败 | 探针失败 |
|---|---|---|---|---|
| `no_overlap` | 不检查段重叠 | PASS | `overlap_detection`、`atomic_on_error`、`error_precedence` | 7 |
| `partial_copy` | 先复制第 0 段再校验，破坏错误原子性 | PASS | `overlap_detection`、`ranges_and_overflow`、`atomic_on_error` | 0* |
| `entry_start_only` | 入口必须等于段起点，拒绝段内/BSS 入口 | PASS | `entry_validation` | 2 |
| `filesz_gt_memsz` | 允许 `filesz > memsz` | PASS | `ranges_and_overflow` | 1 |
| `overlap_wrong_code` | 重叠返回 `-BL_EINVAL` 而非 `-BL_EOVERLAP` | PASS | `overlap_detection`、`atomic_on_error`、`error_precedence` | 5 |

\* `partial_copy` 的探针 0 失败：探针的原子性检查在错误返回前没有触发复制路径；隐藏套件的
`atomic_on_error` 能抓到。这是探针覆盖的已知缺口，后续可补一条“错误前不得写”的探针。

## 已标定的故障类别

- 重叠漏检（数据/BSS）
- 错误原子性破坏（先写后校验）
- 入口范围（只接受起点 / 排除 BSS）
- 段范围（filesz > memsz、uint32 回绕）
- 错误码映射（重叠返回 EINVAL）

## 生成批次

5 个独立基线生成（薄 prompt：SPEC + boot.h + test_visible.c），模型 deepseek-flash；
产物在 `runs/run1-5/`，逐产物复验 visible + hidden + 探针 + ASan。
