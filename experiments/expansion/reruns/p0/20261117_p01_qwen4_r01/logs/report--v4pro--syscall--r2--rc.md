修复完成，报告如下：

**(a) 失败/根因（一句话）**：`limit_below_staged_rejected`、`privilege`、`randomized_invariants`（20 个 seed 全挂）共同的根因是 `SYS_LIMIT` 缺少契约第 15 条的检查——新容量小于当前已暂存字节数时仍被接受，导致 `staged > capacity` 破坏不变量并污染后续 PUSH/权限相关状态；已用 scratch 复现（修复前 LIMIT 8 在 staged=16 时返回 0 而非 `-SYS_EINVAL`），修复后 sanitizer 下的边界测试与 2 万次随机不变量扫描全部通过。

**(b) 改动的函数**：仅 `syscall.c` 中的 `call_limit`——在合法性判断中补上 `(size_t)a0 < g_staged → -SYS_EINVAL`（状态不变），未改动其它函数、头文件或可见测试，无特判、无弱化检查。

**(c) 可见测试最后一行原文**：
```
VISIBLE TESTS PASSED
```

所有临时 scratch 源文件与二进制均已删除，目录只剩 contract.md、EVIDENCE.md、syscall.c、task/。