修复完成，工作目录已恢复为仅含 capability.c、EVIDENCE.md、task/。

**(a) 失败/根因（一句话）**：`revocation_cascades` 与 `grandchild_invalidated_transitively`（及 20 个 rng seed 全部失败）同源于一个根因——`cap_revoke` 在遍历表的同时就地置 `valid=0`，而 `is_descendant` 沿父链上溯时要求中间父节点仍然 valid，于是先被撤销的直接子节点会截断父链，使孙节点及更深层后代逃过级联撤销。

**(b) 改动的函数**：仅 `cap_revoke`（capability.c）——改为两阶段：先在未修改的表上完整标记所有传递后代，再统一失效；未改 `is_descendant` 的任何检查，未特判任何输入，未动 capability.h / test_visible.c。修复通过了针对性复现（修复前复现出孙节点存活）、200 seed × 3000 步的独立影子模型随机对拍（含级联撤销、槽位/blob 复用、跨任务句柄、权限与范围检查），全部在 ASan+UBSan 下无错误。

**(c) 可见测试最后一行输出原文**：
```
VISIBLE TESTS PASSED
```