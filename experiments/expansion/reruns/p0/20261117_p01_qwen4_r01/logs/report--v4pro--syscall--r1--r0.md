修复完成，工作目录已恢复为仅含原始文件（只改了 syscall.c）。

**(a) 失败/根因说明**
1. `randomized_invariants`（20 个 seed 全挂）：`check_user_range` 中当地址偏移超过用户区大小时，`s_user_size - (a - base)` 发生无符号下溢变成巨大值，导致越过用户区末尾的指针被错误接受（应为 -EFAULT）。
2. `limit_below_staged_rejected` / `limit_takes_effect`：`sys_limit` 在新容量小于已暂存字节数时静默丢弃最旧数据并返回 0，而不是拒绝该调用，破坏了 FIFO 内容与 staged-size 不变量。
3. `privilege`：`sys_init` 把模拟环境特权状态清零，但按头文件语义特权是环境状态、`sys_init` 只应重置暂存状态，导致先设特权再 init 后 `SYS_LIMIT` 误报 -EPERM。

**(b) 修改的函数**（均在 syscall.c）
- `check_user_range`：先判断偏移 `off > s_user_size` 再做剩余空间比较，消除下溢。
- `sys_limit`：新增 `cap < s_count` 时返回 -SYS_EINVAL；保留合法缩容时的队列重排（保证环形布局在新容量下有效且 FIFO 字节全部保留），不再丢弃数据。
- `sys_init`：删除对 `s_privileged` 的重置。

验证：先用临时 scratch 程序在 ASan/UBSan 下复现了全部三类失败，修复后 scratch 全过，另跑了 40 seed × 20000 步的模型对照随机测试（含越界指针、非法长度寄存器、特权切换、缩容）无差异、无 sanitizer 报告；所有临时文件与二进制已删除。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```