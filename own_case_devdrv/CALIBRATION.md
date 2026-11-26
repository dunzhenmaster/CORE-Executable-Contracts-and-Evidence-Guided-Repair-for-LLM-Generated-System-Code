# 标定记录：block cache + device registers 隐藏套件（T5）

## 1. 方法

- 正确实现 `reference/cachedev.c` 必须 6/6 通过，且多 rng 稳定、ASan/UBSan 干净。
- ≥4 个"每个只破坏一类能力"的变体（`variants/`）必须各自被**目标测试**抓住。
- 以"是否通过可见测试"区分 TERF 形态与普通失败。

## 2. 结果（默认 rng）

| 实现 | 可见测试 | 隐藏套件 | 逐项探针（14 项；**2026-10-17 复核：现为 24 项**） |
|---|---|---|---|
| `reference/cachedev.c` | PASS | PASS 6/6；rng 1..20 稳定；ASan/UBSan 干净 | 0 失败 |
| `variants/read_cache.c`（把读到的行当干净行缓存） | PASS | FAIL `read_sees_device_dma`、`randomized_invariants` | `flush_leaves_no_cached_copy` / `reads_do_not_cache` 失败 |
| `variants/no_rfo.c`（部分行写不读设备内容、以 0 填充） | PASS | FAIL `partial_line_merge`、`randomized_invariants` | `partial_line_merges` 失败 |
| `variants/truncate_reg.c`（依赖硬件截断寄存器值） | PASS | FAIL `register_width` | `register_wider_value_rejected` 失败 |
| `variants/reentrancy.c`（从活表里发回调） | PASS | FAIL `flush_callbacks_reentrancy` | 回调项失败 |

4/5 产物通过可见测试后被隐藏套件抓住（TERF 形态）；参考实现全过。

## 3. 已标定的故障类别与对应 codebook 取值

| 变体破坏的能力 | 定向检出的测试 | 对应机制/表现（codebook v1.5） |
|---|---|---|
| 读路径缓存了设备侧数据（看不到 DMA） | `read_sees_device_dma` | `stale_cache`；表现 `wrong_output`（读到过期值） |
| 部分行写不保序（未写字节被覆盖成 0） | `partial_line_merge` | `out_of_bounds_access`（写越出请求范围）；表现 `data_corruption` |
| 寄存器宽度不校验（依赖硬件静默截断） | `register_width` | `wrong_abi_width`；表现 `wrong_output` |
| 回调从活表发出（重入即损坏/丢请求） | `flush_callbacks_reentrancy` | `interrupt_reentrancy`；表现 `wrong_output` / `hang` |

这四类正好是 T5 的目标空缺：`stale_cache`、`wrong_abi_width`、`interrupt_reentrancy` 此前在语料两侧皆无。

## 4. 标定中发现并修掉的 3 个测试侧缺陷

1. **跨行写的行数算错**：我用 `cd_write(60, src, 72)` 以为跨 2 行，实际跨 3 行（行 0/1/2）→ 改为 `len 8` 恰好跨 2 行。
2. **回调断言读越界**：用 `g_fired[77]` 检查一个不存在的位置（数组只有 16 项）→ 改为检查 `g_fired_order[3] == 77`。
3. **缓冲区尺寸不足（ASan 抓到）**：随机测试里 `buf[CD_LINE_BYTES]` 但写分支允许 `len` 到 `2*CD_LINE_BYTES` → 越界写；把 `buf`/`got` 都改为 `2*CD_LINE_BYTES`。

## 5. 结论

harness 可用于基线生成批次（四类目标故障均有定向测试）：`harness/run_hidden.sh`、`run_batch.sh [scan]`、`run_asan.sh`、`probe_edges.c`（14 项检查）。
**本轮非目标**：真实 DMA/中断时序、弱内存与屏障语义、多设备、并发（单线程确定性模型）。

> 复核注记（2026-10-17）：`probe_edges.c` 在后续工作中扩充，本文引用的探针项数按**复核时实际运行**的 PASS 行计（syscall 38、devdrv 24）。
