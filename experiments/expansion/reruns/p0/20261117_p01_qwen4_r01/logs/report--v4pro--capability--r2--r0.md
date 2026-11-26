修复完成，报告如下：

**(a) 失败/根因（一句话）**：`basic_ownership_and_io` 及四个 `blob_create_*_denied` 探针的共同根因是 `cap_blob_create` 在拒绝路径上返回了 `-CAP_EINVAL`(-2)/`-CAP_ENOSPC`(-3)，违反了 capability.h 明确规定的"失败一律返回 -1"的接口契约（已用 scratch 测试在修复前复现全部 7 条拒绝路径的返回值错误）。

**(b) 修改的函数**：仅 `cap_blob_create`（capability.c）——将非法 task、零/超大 size、blob 表满、cap 表满四处拒绝返回值统一改为契约规定的 -1；未针对任何具体输入特判，未弱化任何检查，未改动 capability.h 与 test_visible.c。修复后 scratch 测试在普通构建和 ASan/UBSan 下均通过，临时文件与二进制已全部删除。

**(c) 可见测试最后一行输出原文**：
```
VISIBLE TESTS PASSED
```