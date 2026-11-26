interface RepairResult {
  /** One sentence naming the root cause. */
  rootCause: string;
  /** Functions that were changed. */
  functions: string;
  /** The last line printed by the visible test. */
  visible: string;
}

interface Unit {
  /** Task name. */
  task: string;
  /** Independent context id. */
  replicate: number;
  /** Repair workspace (copy of the A1 unit). */
  dir: string;
  /** Header filename. */
  hdr: string;
  /** Implementation filename. */
  impl: string;
}

const UNITS: Unit[] = [
  {
    "task": "allocator",
    "replicate": 4,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01/repair/new-provider-2--glm-5.3-flash--max/allocator/replicate-04",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "allocator",
    "replicate": 5,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01/repair/new-provider-2--glm-5.3-flash--max/allocator/replicate-05",
    "hdr": "allocator.h",
    "impl": "allocator.c"
  },
  {
    "task": "concurrency",
    "replicate": 3,
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01/repair/new-provider-2--glm-5.3-flash--max/concurrency/replicate-03",
    "hdr": "kernel.h",
    "impl": "kernel.c"
  }
];
const REPAIR_TEMPLATE = "你是一名 C 修复工程师。你拿到一个**已通过可见测试、但未通过隐藏验证器**的实现，以及结构化失败证据。请修复根因。\n\n工作目录：{DIR}/\n允许读取的文件**只有**：\n  {DIR}/contract.md\n  {DIR}/task/SPEC.md\n  {DIR}/task/{HDR}\n  {DIR}/task/test_visible.c\n  {DIR}/EVIDENCE.md\n  {DIR}/{IMPL}\n禁止读取任何其它文件或目录（不要打开任何 reference/、harness/、variants/、runs/ 目录；不要上网搜索）。\n\n要求：\n1. 先复现证据里的失败（可见测试必须仍然通过；隐藏验证器不在你的目录里，但证据给出了失败的检查名与观测/期望值）。\n2. 修**根因**：不要针对证据里出现的具体输入做特判，不要删除检查，不要伪造合法值，不要改测试或头文件。只允许修改 {IMPL}。\n3. 修复后重新编译并运行可见测试，必须打印 `VISIBLE TESTS PASSED`。\n4. 不要创建额外的测试文件或文档。\n\n完成后只报告三件事（不要贴大段代码）：\n(a) 根因的一句话说明；\n(b) 改了哪些函数；\n(c) 可见测试最后一行输出的原文。\n";

function fill(t: string, u: Unit): string {
  return t
    .split("{DIR}").join(u.dir)
    .split("{HDR}").join(u.hdr)
    .split("{IMPL}").join(u.impl);
}

phase("修复契约臂未通过隐藏闸门的实现（A2）");

const results = await Promise.all(
  UNITS.map(async (u) => {
    const r = await agent(`repair-${u.task}-run${u.replicate}`).ask<RepairResult>(fill(REPAIR_TEMPLATE, u));
    return {
      task: u.task, replicate: u.replicate,
      rootCause: r.rootCause, functions: r.functions, visible: r.visible,
    };
  }),
);

const passed = results.filter((r) => r.visible.includes("VISIBLE TESTS PASSED")).length;
return {
  conclusion: `${UNITS.length} 个修复单元返回，${passed} 个自报可见测试仍通过；A2 隐藏闸门由主控独立复跑。`,
  units: results,
  verified: ["each repair agent recompiled and ran the visible test in its workspace"],
  notCovered: ["hidden suite, probe and ASan are not run inside the workflow"],
};
