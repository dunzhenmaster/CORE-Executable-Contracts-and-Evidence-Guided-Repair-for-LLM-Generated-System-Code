interface RepairResult {
  /** 每个失败/根因的一句话说明。 */
  root_cause: string;
  /** 改了哪些函数。 */
  functions: string;
  /** 可见测试最后一行原文。 */
  visible: string;
}

interface Unit {
  /** 单元 ID。 */
  unit: string;
  /** 臂：r0 无契约 / rc 有契约。 */
  arm: string;
  /** 工作目录。 */
  dir: string;
  /** 实现文件名。 */
  impl: string;
  /** 头文件名。 */
  header: string;
}

const units: Unit[] = [

  { unit: "v4pro--syscall--r1", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r1/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--syscall--r1", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r1/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--syscall--r2", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r2/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--syscall--r2", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r2/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--syscall--r3", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r3/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--syscall--r3", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r3/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--syscall--r4", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r4/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--syscall--r4", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r4/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--syscall--r5", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r5/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--syscall--r5", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--syscall--r5/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "v4pro--capability--r1", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--capability--r1/r0", impl: "capability.c", header: "capability.h" },
  { unit: "v4pro--capability--r1", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--capability--r1/rc", impl: "capability.c", header: "capability.h" },
  { unit: "v4pro--capability--r2", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--capability--r2/r0", impl: "capability.c", header: "capability.h" },
  { unit: "v4pro--capability--r2", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--capability--r2/rc", impl: "capability.c", header: "capability.h" },
  { unit: "v4pro--capability--r3", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--capability--r3/r0", impl: "capability.c", header: "capability.h" },
  { unit: "v4pro--capability--r3", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--capability--r3/rc", impl: "capability.c", header: "capability.h" },
  { unit: "v4pro--allocator--r1", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r1/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--allocator--r1", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r1/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--allocator--r2", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r2/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--allocator--r2", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r2/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--allocator--r3", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r3/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--allocator--r3", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r3/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--allocator--r4", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r4/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--allocator--r4", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r4/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--allocator--r5", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r5/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--allocator--r5", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--allocator--r5/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "v4pro--concurrency--r1", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r1/r0", impl: "kernel.c", header: "kernel.h" },
  { unit: "v4pro--concurrency--r1", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r1/rc", impl: "kernel.c", header: "kernel.h" },
  { unit: "v4pro--concurrency--r2", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r2/r0", impl: "kernel.c", header: "kernel.h" },
  { unit: "v4pro--concurrency--r2", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r2/rc", impl: "kernel.c", header: "kernel.h" },
  { unit: "v4pro--concurrency--r3", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r3/r0", impl: "kernel.c", header: "kernel.h" },
  { unit: "v4pro--concurrency--r3", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r3/rc", impl: "kernel.c", header: "kernel.h" },
  { unit: "v4pro--concurrency--r4", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r4/r0", impl: "kernel.c", header: "kernel.h" },
  { unit: "v4pro--concurrency--r4", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r4/rc", impl: "kernel.c", header: "kernel.h" },
  { unit: "v4pro--concurrency--r5", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r5/r0", impl: "kernel.c", header: "kernel.h" },
  { unit: "v4pro--concurrency--r5", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/v4pro--concurrency--r5/rc", impl: "kernel.c", header: "kernel.h" },
  { unit: "flash--allocator--r1", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r1/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--allocator--r1", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r1/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--allocator--r2", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r2/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--allocator--r2", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r2/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--allocator--r3", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r3/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--allocator--r3", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r3/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--allocator--r4", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r4/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--allocator--r4", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r4/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--allocator--r5", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r5/r0", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--allocator--r5", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--allocator--r5/rc", impl: "allocator.c", header: "allocator.h" },
  { unit: "flash--syscall--r1", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r1/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--syscall--r1", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r1/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--syscall--r2", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r2/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--syscall--r2", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r2/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--syscall--r3", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r3/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--syscall--r3", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r3/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--syscall--r4", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r4/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--syscall--r4", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r4/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--syscall--r5", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r5/r0", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--syscall--r5", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--syscall--r5/rc", impl: "syscall.c", header: "syscall.h" },
  { unit: "flash--concurrency--r1", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--concurrency--r1/r0", impl: "kernel.c", header: "kernel.h" },
  { unit: "flash--concurrency--r1", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--concurrency--r1/rc", impl: "kernel.c", header: "kernel.h" },
  { unit: "flash--concurrency--r3", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--concurrency--r3/r0", impl: "kernel.c", header: "kernel.h" },
  { unit: "flash--concurrency--r3", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--concurrency--r3/rc", impl: "kernel.c", header: "kernel.h" },
  { unit: "flash--concurrency--r4", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--concurrency--r4/r0", impl: "kernel.c", header: "kernel.h" },
  { unit: "flash--concurrency--r4", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--concurrency--r4/rc", impl: "kernel.c", header: "kernel.h" },
  { unit: "flash--concurrency--r5", arm: "r0", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--concurrency--r5/r0", impl: "kernel.c", header: "kernel.h" },
  { unit: "flash--concurrency--r5", arm: "rc", dir: "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/p0/20261115_p01/workspaces/flash--concurrency--r5/rc", impl: "kernel.c", header: "kernel.h" },
];

function repairPrompt(u: Unit): string {
  const contract = u.arm === "rc"
    ? `\n还有 ${u.dir}/contract.md：权威规格，逐条实现它写明的规则。`
    : "";
  return `你是一名 C 修复工程师。你拿到一个已通过可见测试、但未通过隐藏验证器的实现，以及结构化失败证据。请修复根因。

工作目录：${u.dir}/
允许读取的文件只有这些（都在工作目录内）：${u.impl}、${u.header}、test_visible.c、EVIDENCE.md。${contract}
禁止读取任何其它文件或目录：不要打开 /root 下其它目录，不要查找 reference/、harness/、runs/、variants/、own_case_* 或任何测试套件，不要上网。

要求：
1. 先复现 EVIDENCE.md 里的失败。可见测试必须仍然通过。
2. 修根因：不要针对证据里的具体输入做特判，不要删除/弱化检查，不要伪造合法返回值，不要改 ${u.header} 或 test_visible.c。只允许修改 ${u.impl}。
3. 修复后重新编译并运行可见测试，必须打印 VISIBLE TESTS PASSED：
   cd "${u.dir}" && gcc -std=c11 -O1 -g -I task task/test_visible.c ${u.impl} -o visible && ./visible
4. 可以写临时 scratch 测试或使用 sanitizer 调试，但结束前删除所有临时文件与二进制。
5. 不要创建文档或额外测试文件。

完成后只报告三件事（不要贴大段代码）：(a) 每个失败/根因的一句话说明；(b) 改了哪些函数；(c) 可见测试最后一行输出的原文。`;
}

interface Finding {
  where: string;
  what: string;
  evidence: string;
  status: "verified";
  severity: "high";
}

phase("对 64 个修复单元各跑一轮独立修复");
const replies = await Promise.all(
  units.map(async (u) => {
    const reply = await agent(`修复 ${u.unit} ${u.arm}`, {
      system:
        "You are a careful C repair engineer working alone in an isolated directory. " +
        "Reproduce the reported failure, fix the root cause, and never special-case the " +
        "reported inputs or weaken a check. If the visible test cannot be made to pass, " +
        "say so plainly instead of claiming a pass.",
    }).ask<RepairResult>(repairPrompt(u));
    return { unit: u.unit, arm: u.arm, dir: u.dir, impl: u.impl, reply };
  }),
);

phase("核对每个单元是否写回实现文件");
const missing: string[] = [];
for (const r of replies) {
  const path = `${r.dir}/${r.impl}`;
  const check = await world.run("test", ["-f", path]);
  if (check.exitCode !== 0) missing.push(`${r.unit}/${r.arm}`);
}

const present = replies.length - missing.length;
await artifact.markdown(
  "p01-repair-log",
  [
    "# P0-1 修复批次（r0 无契约 / rc 有契约）",
    "",
    `64 个修复单元中 ${present} 个写回了实现文件。`,
    "",
    ...replies.map((r) =>
      `- ${r.unit}/${r.arm}: ${r.reply.visible || "(无可见测试报告)"}`),
    missing.length ? `\n缺失：${missing.join(", ")}` : "",
  ].join("\n"),
  { title: "P0-1 修复单元落盘状态", description: "修复是否写回实现文件；正确性由主控独立复跑判定。" },
);

const findings: Finding[] = missing.map((m) => ({
  where: m,
  what: "修复 agent 没有写回实现文件",
  evidence: "world.run test -f 返回非零",
  status: "verified",
  severity: "high",
}));

return {
  conclusion: `P0-1 修复批次完成：${present}/64 个单元写回了实现文件。hidden、seeds、probe、ASan（allocator 另有 18 项审计）由主控独立复跑。`,
  findings,
  units: replies.map((r) => ({
    unit: r.unit, arm: r.arm, path: `${r.dir}/${r.impl}`,
    root_cause: r.reply.root_cause, functions: r.reply.functions, visible: r.reply.visible,
  })),
  verified: ["64 个单元逐一 world.run test -f 检查实现落盘"],
  notCovered: ["全部行为闸门由主控在冻结后运行，本工作流不判定修复是否成功"],
};
