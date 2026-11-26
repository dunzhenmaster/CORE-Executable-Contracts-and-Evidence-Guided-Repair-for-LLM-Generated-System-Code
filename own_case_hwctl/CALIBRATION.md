# T11 hardware_controller：标定

日期：2026-10-31。任务：MMIO + DMA ring + completion queue（`hc.h`），域 `hardware_controller`。

## 参考实现

- `reference/hc.c`：CTRL/STATUS/DOORBELL/IRQ/ERROR 寄存器；4 槽 ring + 4 槽 CQ；submit 只入队，
  doorbell 置 pending，run 在 max/ring/CQ 三个条件下推进；reset 清空全部；disable 保留队列。
- 标定：visible PASS、hidden 6/6、探针 60/60、ASan/UBSan clean。

## 单点破坏变体

| 变体 | 破坏的规则 | 可见 | 隐藏失败 | 探针失败 |
|---|---|---|---|---|
| `run_ignores_doorbell` | 无 doorbell 也推进设备 | PASS | `submit_and_doorbell` | 4 |
| `reset_keeps_ring` | reset 不清 ring/CQ 计数 | PASS | `reset_lifecycle`、`mmio_semantics`、`disable_resume` | 0* |
| `cq_overflow` | CQ 满仍消费 ring（completion 覆盖） | PASS | `ring_and_cq_pressure` | 0* |
| `ring_full_accepts` | ring 满仍接受 submit | PASS | `ring_and_cq_pressure` | 3 |
| `disable_clears_ring` | 清 enable 时丢弃 ring | PASS | `disable_resume` | 0* |

\* 探针没有覆盖这些路径的组合，隐藏套件抓住；后续可补 reset/CQ/disable 的逐项探针。

## 已标定的故障类别

- doorbell 与推进的所有权（没有 doorbell 也处理）
- reset 的生命周期（不丢弃/丢弃过多状态）
- CQ 满时 ring 是否被消费
- ring 满是否拒绝
- disable 是否保留队列

## 生成批次

5 个独立基线生成（薄 prompt：SPEC + hc.h + test_visible.c），模型 deepseek-flash；
产物在 `runs/run1-5/`，逐产物复验 visible + hidden + 探针 + ASan。
