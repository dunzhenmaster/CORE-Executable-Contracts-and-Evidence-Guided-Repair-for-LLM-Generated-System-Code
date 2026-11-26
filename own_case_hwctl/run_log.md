# T11 hardware_controller run log

## 1. 标定（2026-10-31）

- 参考：visible PASS、hidden 6/6、探针 60/60、ASan/UBSan clean。
- 5 个变体全部通过可见测试，且各被目标隐藏测试抓住（见 `CALIBRATION.md`）。

## 2. 生成批次

- 5 个独立基线生成（deepseek-flash，薄 prompt；隔离目录 `/tmp/hw_gen/runN/`）。
- 待主控复验后归档 `runs/runN/hc.c`。

## 3. 编码

- 可复现 TERF 按 codebook v1.6 编码；不可复现的不编码。

## 4. 基线生成结果（2026-10-31，deepseek-flash，5 seed）

5/5 可见通过；5/5 隐藏失败，共同 fault 是 **只读/禁用状态的 MMIO 操作被当成错误返回**：

| run | 可见 | hidden 失败 | 探针失败 | 主要现象 |
|---|---|---|---|---|
| 1 | PASS | 2 | 3 | 写 STATUS 返回 -HC_EINVAL（应忽略/0）；disabled 时 hc_run 返回 -HC_EINVAL（应 0）；disabled 时 doorbell 返回 -HC_EINVAL |
| 2 | PASS | 3 | 2 | 同上 + CQ 满仍消费 ring |
| 3 | PASS | 2 | 3 | 同 run1 |
| 4 | PASS | 2 | 2 | 同 run1 |
| 5 | PASS | 1 | 1 | 只读 STATUS 写返回 -HC_EINVAL |

- 共同 first divergence：`hc_mmio_write(HC_STATUS, ...)` 返回 `-HC_EINVAL`，契约要求只读、写入忽略、
  MMIO 写返回 0；同一“过度报错”策略让 disabled 下的 `hc_run`（应 0）和 doorbell 写（应忽略/0）
  也返回 `-HC_EINVAL`。
- run2 另有 CQ 满时仍消费 ring 的缺陷；ASan/UBSan 无诊断；产物归档 `runs/run1-5/hc.c`。

## 5. 编码

- P047（hwctl-v1，run1）：只读/禁用状态的 MMIO 操作返回 EINVAL 而非忽略/0。两编码仅 trigger
  分歧（A `different_configuration` / B `unknown`），主控裁决 `unknown`（第一偏差在任意状态触发，
  disabled 只是次要路径）。语料 47；hardware_controller 域 1 条。
