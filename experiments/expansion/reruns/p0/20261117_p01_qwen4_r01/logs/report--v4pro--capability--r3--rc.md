修复完成，报告如下：

**(a) 失败/根因（各一句话）**
- `other_task_handle_is_not_valid_here` / `granted_handle_is_not_usable_by_the_caller`（及 hidden 的 `rights_are_enforced`、`revocation_cascades`、seed 扫描全败）：根因是句柄编码为 `槽位代数*CAP_MAX_CAPS+槽位`，不同任务在相同槽位/代数下产生完全相同的句柄值，导致他任务的句柄、授予出去的句柄在本任务被误认为合法能力，权利与撤销判定落在错误的能力上。
- `revoke_of_an_invalidated_capability_denied`：同一根因——已失效能力的句柄值与另一任务仍存活的能力句柄值重合，用该值调用 revoke 命中了别人的活能力而返回 0。
- ASan/UBSan 诊断：`cap_lookup` 对负句柄直接做 `handle % CAP_MAX_CAPS` 得到负下标，越界读取全局数组（global-buffer-overflow）。

**(b) 修改的函数**（仅 `capability.c`）
- `cap_lookup`：拒绝负句柄；改为在调用者任务表内扫描"存活且令牌精确匹配"的槽位（句柄是令牌不是下标）。
- `cap_blob_create` / `cap_grant`：改用全局单调递增、永不复用的唯一令牌作为句柄（含 INT_MAX 耗尽保护，不留部分状态），替换原按槽位的代数编码。
- `cap_init`：初始化令牌计数器；`CapEntry` 的 `gen` 字段相应改为 `token`。
- 未改动任何权利/范围/级联检查逻辑，未改 `capability.h` 与 `test_visible.c`。修复后所有探针复现项及契约全量扫查（级联、失效永久性、槽位/blob 复用、权利子集、范围与零长度规则、销毁权限）在 ASan+UBSan 下全部通过。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```
所有临时 scratch 文件与二进制均已删除。