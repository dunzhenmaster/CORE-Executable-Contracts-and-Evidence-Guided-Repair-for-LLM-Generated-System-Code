# T10 network_stack：标定

日期：2026-10-31。任务：IPv4/UDP receive + fragment reassembly（`net.h`），域 `network_stack`。

## 参考实现

- `reference/net.c`：IP 头校验 → UDP/分片语义 → 4 槽位按 (src,dst,id) 重组 → 重叠/冲突严格丢弃 →
  完整后交付一次并释放槽位。
- 标定：visible PASS、hidden 7/7、探针 56/56、ASan/UBSan clean。

## 单点破坏变体

| 变体 | 破坏的规则 | 可见 | 隐藏失败 | 探针失败 |
|---|---|---|---|---|
| `skip_checksum` | 不校验 IPv4 头校验和 | PASS | `basic_and_header`、`error_precedence` | 1 |
| `accept_overlap` | 允许重叠/重复分片覆盖已收字节 | PASS | `fragment_out_of_order`、`overlap_and_conflict` | 2 |
| `no_mf_alignment` | 允许 MF=1 的分片长度不是 8 的倍数 | PASS | `malformed_fragments` | 1 |
| `no_total_check` | 不检查 offset+len 与 total 的关系 | PASS | `overlap_and_conflict`、`malformed_fragments` | 3 |
| `leak_slot` | 交付后不释放重组槽位 | PASS | `capacity_and_isolation` | 1 |

## 已标定的故障类别

- 跳过 IP 校验和
- 重叠/重复分片被接受
- MF 分片长度不对齐 8
- 分片越界/最后一片 total 不符
- 交付后槽位泄漏（容量耗尽）

## 生成批次

5 个独立基线生成（薄 prompt：SPEC + net.h + test_visible.c），模型 deepseek-flash；
产物在 `runs/run1-5/`，逐产物复验 visible + hidden + 探针 + ASan。
