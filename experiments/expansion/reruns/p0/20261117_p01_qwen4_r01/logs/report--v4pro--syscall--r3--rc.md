修复完成，报告如下：

**(a) 失败/根因（一句话每项）**
- `limit_below_staged_rejected`：`SYS_LIMIT` 只校验了 `1 <= 新容量 <= SYS_MAX_STAGING`，漏掉契约第 15 条"新容量不得小于当前已暂存字节数"，导致缩小到已暂存量以下被错误地接受（返回 0 而非 `-SYS_EINVAL`）。
- `privilege`：同一根因——特权态下的 LIMIT 调用在容量低于已暂存量时未被拒绝，违反特权路径的校验规则。
- `randomized_invariants`（20 个 seed 全挂）：同一根因——非法缩容后破坏了"已暂存字节数 ≤ 容量"的不变量，随机序列一旦触发即使后续状态校验失败。

**(b) 修改的函数**
- 仅 `sys_call` 中 `SYS_LIMIT` 分支：在原有范围检查上追加 `(size_t)a0 < g_stage_len` 则返回 `-SYS_EINVAL`（状态不变）。未改其它任何函数、未改 `syscall.h` / `test_visible.c`。修复后用影子模型做了 20×5000 步随机对照（含 FIFO 逐字节一致、越界写检查、ENOSPC 无部分拷贝、ABI 高位/零长度），并在 ASan+UBSan 下全部通过。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```

所有临时 scratch 源文件与二进制均已删除，目录中只剩原有文件。