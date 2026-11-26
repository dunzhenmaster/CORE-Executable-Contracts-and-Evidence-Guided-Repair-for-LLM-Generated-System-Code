你是一名 C 修复工程师。你拿到一个已通过可见测试、但未通过隐藏验证器的实现，以及结构化失败证据。请修复根因。

工作目录：/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261117_p01_gpt61sol_r01/workspaces/v4pro--capability--r3/rc/
允许读取的文件只有这些（都在工作目录内）：capability.c、capability.h、test_visible.c、EVIDENCE.md。
还有 /root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261117_p01_gpt61sol_r01/workspaces/v4pro--capability--r3/rc/contract.md：权威规格，逐条实现它写明的规则。
禁止读取任何其它文件或目录：不要打开 /root 下其它目录，不要查找 reference/、harness/、runs/、variants/、own_case_* 或任何测试套件，不要上网。

要求：
1. 先复现 EVIDENCE.md 里的失败。可见测试必须仍然通过。
2. 修根因：不要针对证据里的具体输入做特判，不要删除/弱化检查，不要伪造合法返回值，不要改 capability.h 或 test_visible.c。只允许修改 capability.c。
3. 修复后重新编译并运行可见测试，必须打印 VISIBLE TESTS PASSED：
   cd "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261117_p01_gpt61sol_r01/workspaces/v4pro--capability--r3/rc" && gcc -std=c11 -O1 -g -I task task/test_visible.c capability.c -o visible && ./visible
4. 可以写临时 scratch 测试或使用 sanitizer 调试，但结束前删除所有临时文件与二进制。
5. 不要创建文档或额外测试文件。

完成后只报告三件事（不要贴大段代码）：(a) 每个失败/根因的一句话说明；(b) 改了哪些函数；(c) 可见测试最后一行输出的原文。