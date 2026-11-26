修复完成，工作目录已恢复干净（只剩原有文件，仅 `syscall.c` 被修改）。

**(a) 失败/根因说明**
- `pop_ptr_null_rejected`：`do_pop` 在空缓冲区时先返回 0、后验指针，导致 NULL 指针被接受——改为先做指针校验再处理空缓冲区语义。
- `pop_range_must_be_fully_valid` / `pointer_validation`：`do_pop` 只校验 `min(length, 已暂存)` 字节而非完整 `[a0, a0+len)` 区间，跨界请求被部分放行——改为校验完整请求区间。
- `limit_below_staged_rejected` / `limit_takes_effect` / `privilege`：`do_limit` 缺少"新容量不得小于已暂存字节数"检查，缩容时静默截断并破坏 FIFO 数据与容量状态——改为返回 `-SYS_EINVAL` 且状态完全不变，成功路径保留全部已暂存字节。
- 附带根因（复现时触发段错误）：`user_range_ok` 未显式拒绝未注册区域（`base==NULL` 但 `size>0` 时低地址被误判合法，导致越界访问）——增加显式守卫。
- `randomized_invariants`：以上根因的组合效应，修复后用 20 个种子 × 20000 步的参考 FIFO 模型对照（含 ASan/UBSan、用户内存快照校验）全部通过。

**(b) 修改的函数**：`user_range_ok`、`do_pop`、`do_limit`（均在 `syscall.c`；未改 `syscall.h`、`test_visible.c`，无特判、无检查弱化）。

**(c) 可见测试最后一行输出原文**：
```
VISIBLE TESTS PASSED
```