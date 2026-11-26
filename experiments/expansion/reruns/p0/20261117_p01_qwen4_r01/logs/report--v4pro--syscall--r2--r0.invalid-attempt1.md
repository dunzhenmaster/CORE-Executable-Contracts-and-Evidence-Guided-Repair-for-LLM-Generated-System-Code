修复完成，临时文件与二进制已全部删除，目录只剩 EVIDENCE.md、syscall.c、task/。

**(a) 失败/根因（一句话 each）：**
- `limit_below_staged_rejected`：`call_limit` 对"新容量低于已暂存字节数"的非法请求返回了 `-SYS_ENOSPC`，而按错误码语义（ENOSPC 专指 PUSH 时暂存空间耗尽）该非法参数应返回 `-SYS_EINVAL`。
- `privilege`：LIMIT 专项套件覆盖了低于已暂存量的限额请求，同一错误码错配导致失败。
- `randomized_invariants`（20 个 seed 全挂）：随机操作序列频繁触发 limit-below-staged 分支，同一根因使返回值不变式在每个 seed 下都被破坏。

**(b) 修改的函数：** 仅 `syscall.c` 中的 `call_limit`（一处错误码由 `-SYS_ENOSPC` 改为 `-SYS_EINVAL`，检查本身与状态保护逻辑未删未弱化，无输入特判）。修复前后用 ASan+UBSan scratch 复现并验证（含 20-seed 随机 FIFO/返回值不变式扫描），修复前失败、修复后通过。

**(c) 可见测试最后一行输出原文：**
```
VISIBLE TESTS PASSED
```