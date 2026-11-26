# 契约与隐藏套件要求：IPv4/UDP receive + reassembly（T10）

本文件是隐藏套件的 oracle 定义，**与 `harness/test_hidden.c` 逐条一致**。基线条件下 agent 只看到
`task/SPEC.md`、薄版 `task/net.h` 与 `task/test_visible.c`；下面的边缘规则不在薄头文件里，是 TERF
的来源。修复阶段会把本文件交给修复 agent —— 因此本文件与隐藏套件必须同源。

## 1. 帧与 IP 头

1. `net_rx(NULL, ...)`、`out == NULL`、`len < 20` → `-NET_EINVAL`。
2. version 必须为 4；IHL 必须是 20..60 且 `IHL <= len`；否则 `-NET_EINVAL`。
3. IP total length 必须满足 `IHL <= total <= len`；否则 `-NET_EINVAL`；帧尾多余字节忽略。
4. IPv4 头校验和必须正确（16 位反码和 = 0xFFFF）；否则 `-NET_ECHECKSUM`。
5. protocol 必须是 UDP（17）；否则 `-NET_EPROTO`。UDP 校验和**不检查**。

## 2. UDP 与不分片

6. 不分片（MF=0, offset=0）：IP payload 至少 8 字节；UDP length 字段必须 `>= 8`、`<= NET_MAX_DATAGRAM`，
   且**等于** IP payload 长度；否则 `-NET_EINVAL` / `-NET_EBIG`。交付时 `out->len = UDP length - 8`。
7. 分片的第一片（offset=0, MF=1）：IP payload 至少 8 字节（含 UDP 头）；UDP length 必须 `>= 8`、
   `<= NET_MAX_DATAGRAM`；第一片 payload 长度必须是 8 的倍数；且 `<= UDP length`；否则
   `-NET_EINVAL` / `-NET_EBIG`。

## 3. 分片与重组

8. offset 以 8 字节为单位；MF=1 的每一片 payload 长度必须是 8 的倍数，否则 `-NET_EINVAL`。
9. 第一片必须先到：非第一片找不到匹配的 (src, dst, id) 槽位 → `-NET_EFRAG`。
10. 槽位以 (src, dst, id) 为键，**协议固定 UDP**；最多 4 个并发重组槽位。第一片找不到空槽 →
    `-NET_ENOSPC`，已存在的槽位不受影响。
11. 第一片的 UDP length 决定该数据报的 total（含 8 字节 UDP 头）。非第一片的 `offset + payload`
    不得超过 total；最后一片（MF=0）的 `offset + payload` 必须**等于** total，否则 `-NET_EINVAL`
    并释放该槽位。
12. 重叠/重复：任一片的字节范围与已收到的字节相交 → `-NET_EOVERLAP`，释放该槽位（严格丢弃整个
    数据报，不做部分保留）。槽位释放后，后续非第一片 → `-NET_EFRAG`。
13. 当 `[0, total)` 全部收到，交付一次（返回 1），释放槽位；`out` 的 payload 是 UDP 头之后的
    `total - 8` 字节，端口与地址来自该数据报。未完成时返回 0。
14. 槽位上的任何硬错误（EINVAL/EOVERLAP）都释放槽位；ENOSPC 不改变已有槽位。
15. `net_init` 清空所有槽位与状态。

## 4. 错误优先级

16. 顺序：参数/长度（EINVAL）→ version/IHL/total（EINVAL）→ checksum（ECHECKSUM）→ protocol
    （EPROTO）→ UDP/分片语义（EBIG/EINVAL/EFRAG/EOVERLAP/ENOSPC）。
17. 不得使用系统分配器、线程、信号、原子操作/内存屏障；不得写宿主文件系统；不得发送任何数据。

## 5. 隐藏套件的 7 项测试

| 测试 | 覆盖 |
|---|---|
| `basic_and_header` | 不分片交付、IHL 选项、尾部多余字节、坏 version/IHL/total/checked/proto |
| `fragment_in_order` | 3 片按序重组、payload/端口、交付后槽位释放 |
| `fragment_out_of_order` | 0/2/1 顺序、完成前重复片 EOVERLAP、完成后重复 EFRAG |
| `overlap_and_conflict` | 重叠片 EOVERLAP、最后一片 total 不符 EINVAL、无第一片的非首片 EFRAG |
| `capacity_and_isolation` | 4 个并发键、第 5 个 ENOSPC、4 个都能完成、net_init 复位 |
| `malformed_fragments` | MF 长度非 8 倍数、offset+len 越界、UDP length 太小/太大、首片太短 |
| `error_precedence` | 坏 checksum 先于 proto；坏 proto 先于 UDP 语义；短帧先于 checksum |
