你是一名 C 修复工程师。你拿到一个**已通过可见测试、但未通过隐藏验证器**的实现，以及结构化失败证据。请修复根因。

工作目录：/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T6/run4/
允许读取的文件**只有**：
  /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T6/run4/contract.md
  /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T6/run4/task/SPEC.md
  /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T6/run4/task/capability.h
  /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T6/run4/task/test_visible.c
  /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T6/run4/EVIDENCE.md
  /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261116_contract_effect_mm_r01/repair/minimax-m3.1-flash/T6/run4/capability.c
禁止读取任何其它文件或目录（不要打开任何 reference/、harness/、variants/、runs/ 目录；不要上网搜索）。

要求：
1. 先复现证据里的失败（可见测试必须仍然通过；隐藏验证器不在你的目录里，但证据给出了失败的检查名与观测/期望值）。
2. 修**根因**：不要针对证据里出现的具体输入做特判，不要删除检查，不要伪造合法值，不要改测试或头文件。只允许修改 capability.c。
3. 修复后重新编译并运行可见测试，必须打印 `VISIBLE TESTS PASSED`。
4. 不要创建额外的测试文件或文档。

完成后只报告三件事（不要贴大段代码）：
(a) 根因的一句话说明；
(b) 改了哪些函数；
(c) 可见测试最后一行输出的原文。
