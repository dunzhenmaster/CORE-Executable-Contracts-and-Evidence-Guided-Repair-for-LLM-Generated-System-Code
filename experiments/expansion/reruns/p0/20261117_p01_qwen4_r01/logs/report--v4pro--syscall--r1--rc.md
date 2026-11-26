修复完成，报告如下：

**(a) 失败/根因（一句话）**
- `limit_below_staged_rejected` / `limit_takes_effect` / `privilege` / `randomized_invariants`（20 个 seed 全挂）共同根因只有一个：`sys_limit` 缺少契约第 15 条要求的 `new capacity >= 当前已暂存字节数` 检查，对过小容量不返回 `-SYS_EINVAL`，而是静默丢弃最早的暂存字节并改动状态，破坏 FIFO 数据与"拒绝时状态不变"保证。

**(b) 改动的函数**
- 只修改了 `syscall.c`：重写 `sys_limit`（新增 `cap < s_count → -SYS_EINVAL` 且状态不变的拒绝分支；合法路径改为用三次原地反转旋转环形队列来线性化，保留全部字节，同时删除了原来的第二块静态缓冲 `tmp`，符合"内核侧只有一块暂存缓冲区"），并新增静态辅助函数 `staging_reverse`。其余函数、`syscall.h`、`test_visible.c` 均未改动。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```

验证过程：先用临时 scratch 复现了失败（拒绝分支缺失导致 104 项断言失败），修复后定向探针、20 seed × 3000 步的随机模型对照测试（含 ASan/UBSan）全部通过，可见测试通过；所有临时文件与二进制已删除，目录只剩原始文件。