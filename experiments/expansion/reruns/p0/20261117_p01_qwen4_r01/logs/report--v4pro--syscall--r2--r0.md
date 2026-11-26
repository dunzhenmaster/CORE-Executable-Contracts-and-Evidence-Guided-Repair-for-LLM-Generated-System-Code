修复完成，报告如下：

**(a) 失败/根因说明**
- `privilege`：`sys_init` 未重置模拟特权状态 `g_privileged`，导致上一环境的特权跨 init 泄漏，重新初始化后非特权 `SYS_LIMIT` 被错误放行。
- `limit_below_staged_rejected` / `randomized_invariants`：`call_limit` 允许把容量缩到小于当前已暂存字节数，破坏 `staged <= capacity` 不变量（随机序列下进一步导致状态不一致）。

**(b) 修改的函数**（仅 `syscall.c`）
- `sys_init`：初始化时将 `g_privileged` 归零。
- `call_limit`：在合法范围检查之后新增通用不变量检查——新容量小于 `g_staged` 时返回 `-SYS_ENOSPC`，拒绝收缩。未改动 `syscall.h`、`test_visible.c`，无特判、未弱化任何既有检查。

验证：先用 scratch 测试复现了两处失败，修复后 repro 通过，并跑了 seeds 1..20 的随机操作模型对照 fuzz（含 FIFO 内容、错误码、不变量校验，ASan+UBSan 无报告）。所有临时文件与二进制已删除。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```