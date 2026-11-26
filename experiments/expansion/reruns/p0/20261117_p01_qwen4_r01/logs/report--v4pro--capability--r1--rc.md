修复完成。报告如下：

**(a) 失败/根因（一句话each）**
- `revocation_cascades` / `grandchild_invalidated_transitively`（及 20 个 seed 全挂）：`cap_revoke` 在遍历表的同时逐个置 `valid=0`，而 `is_descendant` 沿父链上溯时遇到已失效的父节点就中止，导致先被杀掉的中间层（B）之后的孙代（C）被误判为"非后代"而存活——级联不传递。
- 附带根因：`cap_grant` 的参数校验顺序与契约 §9 不符（先查 `CAP_GRANT` 权利再查 `rights`/`to_task` 合法性），在"权利缺失 + 参数非法"叠加时返回 `-CAP_EPERM` 而契约规定 `-CAP_EINVAL`。

**(b) 修改的函数（仅 capability.c）**
- `cap_revoke`：改为两阶段——先在派生树完整时标记全部后代（`doomed` 位图），再统一失效，被调用能力本身保留；无任何特判、未弱化检查。
- `cap_grant`：仅重排既有校验顺序为 句柄→`to_task`→`rights` 位合法性（EINVAL），再 `CAP_GRANT`/子集（EPERM），再 ENOSPC；检查一条未删。

验证：先用 scratch 复现了孙代存活（`c read=4` 应为 `-2`）；修复后契约边缘规则全套 scratch 检查 + 20 seeds × 3000 ops 的模型对照 fuzz 在 ASan/UBSan 下全部通过，且同一 fuzz 对原始代码确认失败（证明修的是真根因）。所有临时文件与二进制已删除，`capability.h`、`test_visible.c` 未动。

**(c) 可见测试最后一行输出原文**
```
VISIBLE TESTS PASSED
```