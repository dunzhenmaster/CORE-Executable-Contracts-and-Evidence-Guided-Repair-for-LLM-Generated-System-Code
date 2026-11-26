# T8 bootloader run log

## 1. 标定（2026-10-31）

- 参考实现：visible PASS、hidden 7/7、probe 40/40、ASan/UBSan clean。
- 5 个变体全部通过可见测试，且各被目标隐藏测试抓住（见 `CALIBRATION.md`）。

## 2. 生成批次

- 5 个独立基线生成（deepseek-flash，薄 prompt；隔离目录 `/tmp/boot_gen/runN/`）。
- 待主控复验后归档到 `runs/runN/boot.c`。

## 3. 编码

- 若产物出现可复现 TERF，按 codebook v1.6 编码为 P 系列新 case；不可复现的不编码。

## 4. 基线生成结果（2026-10-31，deepseek-flash，5 seed）

5/5 可见通过；5/5 被隐藏套件抓住，主要是**错误码映射**：

| run | 可见 | hidden 失败 | 探针失败 | 现象 |
|---|---|---|---|---|
| 1 | PASS | 2 | 3 | `filesz > memsz` 返回 EINVAL（应 EFAULT）；段表截断返回 EFAULT（应 EINVAL） |
| 2 | PASS | 1 | 2 | `filesz > memsz` 返回 EINVAL（应 EFAULT） |
| 3 | PASS | 2 | 4 | 同上 + 短镜像返回 EFAULT（应 EINVAL） |
| 4 | PASS | 1 | 2 | 同上（`filesz > memsz`） |
| 5 | PASS | 1 | 2 | 同上（`filesz > memsz`） |

- 产物的共同 first divergence：`bl_load` 在 `filesz > memsz` 时返回 `-BL_EINVAL`，契约要求
  `-BL_EFAULT`；run1/run3 还把“头部/段表长度不足”返回 `-BL_EFAULT`，契约要求 `-BL_EINVAL`。
- ASan/UBSan 无独立诊断（纯错误码/控制流），说明这是语义层 TERF，不是内存安全。
- 归档：`runs/run1-5/boot.c`。

## 5. 标定变体与产物的区别

变体 `filesz_gt_memsz` 是“接受 filesz>memsz 并复制”，产物是“拒绝但返回错码”；两者都命中
`ranges_and_overflow`，但机制不同（接受非法输入 vs 错误码映射）。编码时以产物的实际 first
divergence 为准。
