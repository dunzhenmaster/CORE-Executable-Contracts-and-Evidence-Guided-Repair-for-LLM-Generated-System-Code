# T10 network_stack run log

## 1. 标定（2026-10-31）

- 参考：visible PASS、hidden 7/7、探针 56/56、ASan/UBSan clean。
- 5 个变体全部通过可见测试，且各被目标隐藏测试抓住（见 `CALIBRATION.md`）。

## 2. 生成批次

- 5 个独立基线生成（deepseek-flash，薄 prompt；隔离目录 `/tmp/net_gen/runN/`）。
- 待主控复验后归档 `runs/runN/net.c`。

## 3. 编码

- 可复现 TERF 按 codebook v1.6 编码；不可复现的不编码。

## 4. 基线生成结果（2026-10-31，deepseek-flash，5 seed）

5/5 可见通过；5/5 隐藏失败，且 5/5 都至少有一条硬错误路径不释放重组槽位：

| run | 可见 | hidden 失败 | 探针失败 | 主要现象 |
|---|---|---|---|---|
| 1 | PASS | 5 | 6 | 重叠/重复后槽位存活；第 5 键被接受（REASM_SLOTS=8）；total<IHL 判在 checksum 之后；UDP length 1025..1032 被放行 |
| 2 | PASS | 5 | 6 | 同 run1 |
| 3 | PASS | 4 | 5 | 重叠后槽位存活；第 5 键；MF 非 8 倍数被接受 |
| 4 | PASS | 3 | 3 | 末片 total 冲突后槽位存活；第 5 键；超大 UDP length |
| 5 | PASS | 4 | 5 | 重叠后槽位存活；第 5 键；超大 UDP length |

- 共同 fault：`-NET_EOVERLAP` / `-NET_EINVAL` 等硬错误只返回错误码，没有 `slot_free`，部分重组
  的数据报继续存活，后续分片仍可完成并交付（契约要求严格丢弃 + 之后非首片 `-NET_EFRAG`）。
- 第二个系统性 fault：`REASM_SLOTS=8`，而薄 prompt 未给 4 槽上限（候选 P047，未编码）。
- 另有输入校验类：total<IHL 在 checksum 之后检查、UDP length 上界写成 `udp_len-8 > MAX`、
  MF 长度非 8 倍数。ASan/UBSan 无诊断；产物归档 `runs/run1-5/net.c`。

## 5. 编码

- P046（netstack-v1，run1）：重叠/硬错误后不释放槽位 → 数据报仍可交付。两编码仅机制层分歧
  （A `incorrect_ownership` / B `state_machine_error`），主控按 codebook §4.5 生命周期定义裁决为
  `state_machine_error`。语料 46；network_stack 域 1 条。
