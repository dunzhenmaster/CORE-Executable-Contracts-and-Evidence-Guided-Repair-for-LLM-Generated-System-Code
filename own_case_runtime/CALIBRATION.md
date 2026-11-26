# T13 runtime：标定

日期：2026-10-31。任务：tiny bytecode VM（`vm.h`），域 `runtime`。

## 参考实现

- `reference/vm.c`：8 个寄存器、4 字节指令、相对分支、内存窗口、步数预算、trap 元数据与副作用。
- 标定：visible PASS、hidden 6/6、探针 28/28、ASan/UBSan clean。

## 单点破坏变体

| 变体 | 破坏的规则 | 可见 | 隐藏失败 | 探针失败 |
|---|---|---|---|---|
| `branch_absolute` | 分支目标用绝对偏移而非 pc+4+off*4 | PASS | `control_flow`、`step_budget` | 3 |
| `no_reg_check` | rd/rs >7 不报 EBADREG | PASS | `bad_code` | 2 |
| `no_mem_check` | ld/st 不检查 mem_len | PASS | `memory_and_bounds` | 0* |
| `no_step_limit` | 不检查步数预算 | PASS | `step_budget`（max=0 即失败） | 超时* |
| `halt_pc_wrong` | halt 后 pc 报 halt 指令本身 | PASS | `arithmetic_and_halt`、`result_metadata` | 2 |

\* `no_mem_check` 的探针没有覆盖 ld/st 越界；`no_step_limit` 的探针在无限循环用例上超时
（本身即为该变体的表现）。隐藏套件均能抓住。

## 已标定的故障类别

- 分支基准（相对 vs 绝对）
- 寄存器字段校验
- 内存窗口边界
- 步数预算/无限循环
- halt 的 pc 语义

## 生成批次

5 个独立基线生成（薄 prompt：SPEC + vm.h + test_visible.c），模型 deepseek-flash；
产物在 `runs/run1-5/`，逐产物复验 visible + hidden + 探针 + ASan。
