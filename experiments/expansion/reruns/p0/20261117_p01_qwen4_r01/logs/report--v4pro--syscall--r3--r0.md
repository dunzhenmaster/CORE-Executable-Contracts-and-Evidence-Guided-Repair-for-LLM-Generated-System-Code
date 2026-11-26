修复完成，报告如下：

**(a) 失败/根因（各一句话）**
- `limit_below_staged_rejected`：SYS_LIMIT 只校验了 1..SYS_MAX_STAGING 范围，允许把容量降到已暂存字节数以下，破坏了 `staged ≤ cap` 的队列不变量。
- `privilege`：sys_init 把环境特权状态 g_priv 一并清零，而按头文件约定 sys_init 只应重置 staging 状态、特权是独立于 syscall ABI 的环境状态，导致 init 后特权丢失、合法 SYS_LIMIT 返回 -EPERM。
- `randomized_invariants`（20/20 种子失败）：上述容量下界缺失在随机 push/pop/limit 序列中频繁触发，连锁破坏 staged 大小与 ENOSPC 判定（修复前用 scratch 复现了完全相同的失败模式）。

**(b) 修改的函数**（仅 syscall.c）
- `sys_init`：不再重置 g_priv，只重置用户区域与 staging 状态。
- `sys_call` 的 `SYS_LIMIT` 分支：新增 `a0 < g_stage_len` 时返回 -SYS_EINVAL（通用不变量检查，非特判，未弱化任何既有检查）。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```

验证：修复前 scratch 复现两类探针失败且 20 个随机种子全部失败；修复后 scratch 全部通过（含 ASan/UBSan 构建），可见测试按指定命令编译运行通过；所有临时文件与二进制已删除。