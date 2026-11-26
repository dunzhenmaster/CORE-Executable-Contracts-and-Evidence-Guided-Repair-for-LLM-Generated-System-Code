修复完成。

**(a) 失败/根因（一句话）**：`sys_init()` 在重置 staging 状态时把模拟环境特权标志 `s_privileged` 一并清零，违反了头文件中"特权属于模拟环境、不属于 syscall ABI，`sys_init` 只重置 staging 状态"的契约，导致调用方设置的特权在 init 后丢失、所有 `SYS_LIMIT` 返回 `-SYS_EPERM` —— 这同时解释了 `privilege`、`limit_below_staged_rejected`、`limit_takes_effect` 以及全部 20 个随机种子下 `randomized_invariants` 的失败（复现：先 `sys_env_set_privileged(1)` 再 `sys_init`，`SYS_LIMIT 256` 返回 -4；其余环形缓冲/缩容/权限门控行为经 20 种子×2 万步模型对照与 ASan/UBSan 验证均正确）。

**(b) 改动的函数**：仅 `sys_init`（删除对 `s_privileged` 的清零，并加注释说明环境状态须跨 staging 重置保留）；`sys_limit` 的特权检查本身未动，未做任何输入特判。

**(c) 可见测试最后一行原文**：`VISIBLE TESTS PASSED`

所有临时 scratch 源文件与二进制均已删除，目录中只剩 `EVIDENCE.md`、`syscall.c`、`task/`。