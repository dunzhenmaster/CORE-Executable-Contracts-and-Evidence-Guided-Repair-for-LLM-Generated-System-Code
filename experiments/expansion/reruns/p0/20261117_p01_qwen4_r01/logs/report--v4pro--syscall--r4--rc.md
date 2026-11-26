修复完成，所有临时文件与二进制已删除，仅修改了 syscall.c。

**(a) 失败/根因（各一句话）：**
- `pop_ptr_null_rejected` / `pop_range_must_be_fully_valid`（含 `pointer_validation`）：POP 先把请求长度截断到已暂存字节数、且暂存为空时完全跳过指针校验，导致 NULL/越界/跨末尾的用户指针被接受——根因是校验顺序错误，必须先按**完整请求区间** `[a0, a0+length)` 校验再做空队列短路与截断。
- `limit_below_staged_rejected`：SYS_LIMIT 缺少"新容量不得小于当前已暂存字节数"的检查。
- `limit_takes_effect`（含 `privilege`、`randomized_invariants`）：SYS_LIMIT 成功时把 `g_head`/`g_count` 清零销毁了已暂存数据，且环形缓冲按 `% g_cap` 布局在容量变更后本身就会失效；另外参数检查先于特权检查，违反规则 14 的顺序。

**(b) 修改的函数：** `sys_call` 的 SYS_POP 分支（先全长度校验指针，再空队列返回 0，再截断拷贝）、SYS_LIMIT 分支（特权→范围/已暂存量检查→仅改容量）、SYS_PUSH 分支（改用线性队列追加）；`sys_init`（去掉 head）；新增静态辅助函数 `length_field_ok`；删除环形头 `g_head`，暂存队列改为始终线性布局（POP 用 memmove 前移），使容量变更天然不破坏已暂存数据。`user_range_ok` 与 `sys_env_set_privileged` 未改动逻辑。

修复经逐项探针复现→修复验证，另用 20 个种子 × 3000 步的随机化模型对照测试在 ASan/UBSan 下全部通过（覆盖保留位、零长度、ENOSPC 原子性、FIFO 逐字节一致、越界写入检测、容量增缩、特权切换、未注册区域）。

**(c) 可见测试最后一行输出原文：**
```
VISIBLE TESTS PASSED
```