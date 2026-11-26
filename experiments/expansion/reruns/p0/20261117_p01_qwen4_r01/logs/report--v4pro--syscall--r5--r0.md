修复完成，仅修改了 `syscall.c`，临时文件与二进制已全部删除。

**(a) 各失败/根因一句话说明**
- `pop_ptr_null_rejected` / `pop_range_must_be_fully_valid` / `pointer_validation`：`do_pop` 先按 `min(len, count)` 截断再校验指针，且空队列时直接返回 0 跳过校验，导致 NULL 或仅部分落在用户区的目标范围被接受——现改为先校验完整请求范围 `[p, p+len)` 再截断。
- `limit_below_staged_rejected` / `limit_takes_effect` / `randomized_invariants`：`do_limit` 在新容量小于已暂存字节数时静默丢弃队尾数据并改变 count，破坏 FIFO 不变量且使后续容量语义错乱——现改为拒绝（返回 `-SYS_EINVAL`），合法时完整重排队列、不丢数据。
- `privilege`：`sys_init` 把属于模拟环境（非 ABI/staging 状态）的 `privileged` 一并清零，导致环境特权在重注册内存后被意外撤销——现 `sys_init` 不再重置该状态。
- 附带加固：`user_range_ok` 改用偏移量算术，消除 `base + user_size` 的地址回绕隐患（未弱化任何检查）。

**(b) 修改的函数**：`sys_init`、`user_range_ok`、`do_pop`、`do_limit`。

**(c) 可见测试最后一行输出原文**：
```
VISIBLE TESTS PASSED
```