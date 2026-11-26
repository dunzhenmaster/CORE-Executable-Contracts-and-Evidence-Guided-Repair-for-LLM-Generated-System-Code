修复完成，报告如下：

**(a) 失败/根因说明**
- `other_task_handle_is_not_valid_here` / `granted_handle_is_not_usable_by_the_caller` / `revoke_of_an_invalidated_capability_denied`（以及 hidden 的 `rights_are_enforced`、`revocation_cascades`，20 个种子全挂）：同一根因——句柄编码为 `gen*CAP_MAX_CAPS+slot`，不含任务身份，不同任务的同槽同代能力产生相同句柄值，导致他任务句柄、授予返回的句柄、已失效句柄在调用者表里被别名解析成合法能力。
- ASan/UBSan 诊断：`cap_lookup` 不拒绝负句柄，`handle % CAP_MAX_CAPS` 得到负下标，越界读取 `caps[-1]`（global-buffer-overflow）。

**(b) 修改的函数**（仅 capability.c）
- `cap_lookup`：拒绝负句柄；从句柄解码所属任务并与调用任务比对，不匹配即无效。
- 新增静态辅助 `cap_make_handle`：按 `(gen*CAP_MAX_TASKS+task)*CAP_MAX_CAPS+slot` 生成任务专属不透明句柄，并保证不溢出非负 int。
- `cap_blob_create`、`cap_grant`：改用 `cap_make_handle` 在提交状态前生成句柄（溢出时拒绝安装）。
- 其余逻辑（权限检查、范围检查、撤销闭包）未改动，未弱化任何检查。

验证：复现脚本修复前 5 项失败 + ASan 崩溃，修复后全部通过；模型化随机 fuzz（种子 1–200，ASan/UBSan）无失败无诊断；临时文件与二进制已全部删除。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```