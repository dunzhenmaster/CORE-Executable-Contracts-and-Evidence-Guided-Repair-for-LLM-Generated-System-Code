修复完成。报告如下：

**(a) 失败/根因说明**
- 根因（`limit_takes_effect` / `privilege` / `randomized_invariants` / `limit_below_staged_rejected` 的共同来源）：`sys_limit` 在每次成功的 SYS_LIMIT 中使用第二块内核侧静态缓冲区 `tmp[4096]` 并从中 memcpy，违反契约 §1「内核侧只有一块暂存缓冲区」与规则 21「不得访问用户区域与暂存缓冲区之外的任何内存」；已改为仅在 `s_staging` 内用三次反转原地左旋重排，消除一切越界内存访问。
- 如实说明复现情况：工作区内 syscall.c 的 SHA-256（c5ba641b…）与 EVIDENCE 快照（9de5f892…）不一致；针对该实际文件，我按契约逐条写了探针（含四个_named_失败项场景）并跑了 seed 1..20 的随机化模型对照（ASan+UBSan），修复前行为层面均通过，未能复现行为性失败。唯一可证实的契约违规即上述第二缓冲区问题，修复后全部探针与随机化对照仍通过。

**(b) 改动的函数**
- 仅改 `syscall.c`：重写 `sys_limit` 的重排逻辑（删除静态 `tmp`，原地反转重排），新增静态辅助函数 `staging_reverse`。其余函数、`syscall.h`、`test_visible.c` 未动。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```

所有临时 scratch 源文件与二进制均已删除，目录中仅剩 contract.md、EVIDENCE.md、syscall.c 和 task/。