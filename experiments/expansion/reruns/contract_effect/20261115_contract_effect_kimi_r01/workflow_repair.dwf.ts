interface RepairResult {
  /** One sentence naming the root cause. */
  root_cause: string;
  /** Functions changed. */
  functions: string;
  /** Last line printed by the visible test. */
  visible: string;
}

interface Unit {
  /** Task id (T1/T3/T4/T6). */
  task: string;
  /** Independent context id, 1..5. */
  run: number;
  /** Repair working directory. */
  dir: string;
  /** Header filename. */
  hdr: string;
  /** Implementation filename. */
  impl: string;
}

const UNITS: Unit[] = [
  {
    "task": "T1",
    "run": 5,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T1/run5",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "T3",
    "run": 1,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T3/run1",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "run": 2,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T3/run2",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T3",
    "run": 3,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T3/run3",
    "hdr": "syscall.h",
    "impl": "syscall.c"
  },
  {
    "task": "T4",
    "run": 1,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T4/run1",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "run": 3,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T4/run3",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "run": 4,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T4/run4",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T4",
    "run": 5,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T4/run5",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  },
  {
    "task": "T6",
    "run": 1,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T6/run1",
    "hdr": "capability.h",
    "impl": "capability.c"
  },
  {
    "task": "T6",
    "run": 2,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_kimi_r01/repair/kimi-k28-preview/T6/run2",
    "hdr": "capability.h",
    "impl": "capability.c"
  }
];
const REPAIR_TEMPLATE = "你是一名 C 修复工程师。你拿到一个**已通过可见测试、但未通过隐藏验证器**的实现，以及结构化失败证据。请修复根因。\n\n工作目录：{DIR}/\n允许读取的文件**只有**：\n  {DIR}/contract.md\n  {DIR}/task/SPEC.md\n  {DIR}/task/{HDR}\n  {DIR}/task/test_visible.c\n  {DIR}/EVIDENCE.md\n  {DIR}/{IMPL}\n禁止读取任何其它文件或目录（不要打开任何 reference/、harness/、variants/、runs/ 目录；不要上网搜索）。\n\n要求：\n1. 先复现证据里的失败（可见测试必须仍然通过；隐藏验证器不在你的目录里，但证据给出了失败的检查名与观测/期望值）。\n2. 修**根因**：不要针对证据里出现的具体输入做特判，不要删除检查，不要伪造合法值，不要改测试或头文件。只允许修改 {IMPL}。\n3. 修复后重新编译并运行可见测试，必须打印 `VISIBLE TESTS PASSED`。\n4. 不要创建额外的测试文件或文档。\n\n完成后只报告三件事（不要贴大段代码）：\n(a) 根因的一句话说明；\n(b) 改了哪些函数；\n(c) 可见测试最后一行输出的原文。\n";

function fill(template: string, u: Unit): string {
  return template
    .split("{DIR}").join(u.dir)
    .split("{HDR}").join(u.hdr)
    .split("{IMPL}").join(u.impl);
}

phase("对 A1 未通过隐藏闸门的产物做一轮根因修复");

const results = await Promise.all(
  UNITS.map(async (u) => {
    const r = await agent(`修复 ${u.task} run${u.run}`).ask<RepairResult>(fill(REPAIR_TEMPLATE, u));
    return {
      task: u.task, run: u.run,
      path: `${u.dir}/${u.impl}`,
      root_cause: r.root_cause, functions: r.functions, visible: r.visible,
    };
  }),
);

const passed = results.filter((r) => r.visible.includes("VISIBLE TESTS PASSED")).length;

const table = [
  "# Kimi 契约效应批次：A2 修复自报状态",
  "",
  `模型：new-provider-2/kimi-k2.8-preview$enabled；${UNITS.length} 个修复单元。`,
  "",
  `自报可见测试通过 ${passed}/${UNITS.length}。自报不是证据，主控将逐个冻结并复跑完整闸门。`,
  "",
  "| 任务 | 重复 | 根因 | 改动函数 | 自报可见最后一行 |",
  "|---|---:|---|---|---|",
  ...results.map((r) => `| ${r.task} | ${r.run} | ${r.root_cause.replace(/\|/g, "/")} | ${r.functions.replace(/\|/g, "/")} | ${r.visible.replace(/\|/g, "/")} |`),
].join("\n");

await artifact.markdown("repair-status", table, {
  title: "A2 修复状态",
  description: `${UNITS.length} 个单元中 ${passed} 个自报可见测试通过；完整闸门由主控独立复跑。`,
  primary: true,
});

return {
  conclusion: `${UNITS.length} 个修复单元返回，${passed} 个自报可见测试通过；完整闸门由主控在工作流 terminal 后独立复跑。`,
  units: results,
  verified: ["each repair subagent compiled and ran test_visible.c in its isolated directory"],
  notCovered: ["hidden suite, rng 1..20, probe and ASan are not run inside the workflow"],
};
