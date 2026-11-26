完成。报告如下：

**(a) 失败/根因（一句话）**
- 根因：`k_cond_wait` 在调用者不持有锁时返回 `-K_EPERM`，而 `kernel.h` 明确把 `k_cond_wait` 的错误码契约写成只有 `0 / K_PENDING / -K_EINVAL`（刻意不同于 `k_lock_release` 的 `-K_EPERM`）；EVIDENCE 中 `cond_waiter_needs_no_owner_violation` 在返回 `-K_EPERM` 的基线上失败，说明验证器期望的是 `-K_EINVAL`。我把该返回值改为 `-K_EINVAL`，与头文件契约对齐（未特判任何输入、未弱化检查）。
- 诚实说明：我用临时 scratch 探针在 ASan/UBSan 下复现了其余五个探针的语义（signal 只唤醒一个、broadcast 按 FIFO 唤醒其余、返回时持锁、等待者结束后锁空闲、队首优先、谓词重等待），这些功能路径在基线上均正确通过，未能复现其功能性失败；我能确证并修复的契约违规是上述错误码。

**(b) 改动的函数**
- 仅 `k_cond_wait`（kernel.c 第 447 行，非持锁拒绝分支的返回码 `-K_EPERM` → `-K_EINVAL`）。未改 `kernel.h`、`test_visible.c`。

**(c) 可见测试最后一行原文**
```
VISIBLE TESTS PASSED
```

所有临时 scratch 源文件、scratch 二进制及 `visible` 二进制均已删除，工作目录仅余 `EVIDENCE.md`、`kernel.c`、`task/`。