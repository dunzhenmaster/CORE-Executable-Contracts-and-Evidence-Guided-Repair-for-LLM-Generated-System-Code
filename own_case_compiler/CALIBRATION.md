# T12 compiler：标定

日期：2026-10-31。任务：两级式小汇编器（`as.h`），域 `compiler`。

## 参考实现

- `reference/as.c`：行/注释/标签解析、两级（收集标签与指令 → 解析分支并编码）、精确 4 字节编码、
  错误行号、输出容量与原子性。
- 标定：visible PASS、hidden 6/6、探针 36/36、ASan/UBSan clean。

## 单点破坏变体

| 变体 | 破坏的规则 | 可见 | 隐藏失败 | 探针失败 |
|---|---|---|---|---|
| `beqz_absolute` | beqz 偏移写成绝对目标而非相对 | PASS | `basic_encoding`、`branch_and_pc` | 2 |
| `beqz_forward_unresolved` | beqz 只解析后向标签 | PASS | `basic_encoding`、`branch_and_pc` | 2 |
| `duplicate_last_wins` | 重复标签不报错，后者覆盖 | PASS | `label_errors` | 1 |
| `bad_reg_mask` | r8/r9 被当成合法寄存器 | PASS | `operand_errors`、`error_metadata` | 4 |
| `out_len_on_error` | 容量错误前就设置 out_len | PASS | `capacity_atomic` | 1 |

## 已标定的故障类别

- 分支偏移的基准（相对/绝对）与前向标签解析
- 重复标签/标签表容量
- 寄存器范围
- 失败时 out_len/输出的原子性

## 生成批次

5 个独立基线生成（薄 prompt：SPEC + as.h + test_visible.c），模型 deepseek-flash；
产物在 `runs/run1-5/`，逐产物复验 visible + hidden + 探针 + ASan。
