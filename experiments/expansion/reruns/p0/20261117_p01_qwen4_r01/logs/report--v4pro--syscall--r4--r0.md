修复完成，工作区已清理（仅剩原有文件，`syscall.c` 为唯一改动）。

**(a) 失败/根因（各一句话）：**
- `pop_ptr_null_rejected` / `pop_range_must_be_fully_valid`（pointer_validation 类）：POP 先把长度钳制到已暂存字节数、且队列为空时完全跳过指针校验，导致 NULL 指针或 requested 范围部分越界的 POP 被接受——改为在钳制前对完整请求范围做 `user_range_ok` 校验。
- `privilege`：SYS_LIMIT 先校验参数再查权限，未特权时用非法参数得到 EINVAL 而非 EPERM——改为权限检查最先。
- `limit_below_staged_rejected`：SYS_LIMIT 允许新容量小于已暂存字节数并直接丢弃数据——改为新容量 < 已暂存量时返回 -SYS_ENOSPC 且状态不变。
- `limit_takes_effect`（含 randomized_invariants）：SYS_LIMIT 粗暴地把 head/count 清零，销毁了队列数据——改为把环形队列按 FIFO 顺序重新线性化到新容量，保留全部暂存数据，新容量随即生效。

**(b) 改动的函数：** 仅 `sys_call` 中的 `SYS_POP` 分支和 `SYS_LIMIT` 分支（未改 syscall.h、test_visible.c，未特判任何证据输入）。

验证：复现探针修复前 12 项失败、修复后全过；seeds 1..20 的随机模型对照测试在 ASan+UBSan 下全部一致；临时文件与二进制均已删除。

**(c) 可见测试最后一行输出原文：**
```
VISIBLE TESTS PASSED
```