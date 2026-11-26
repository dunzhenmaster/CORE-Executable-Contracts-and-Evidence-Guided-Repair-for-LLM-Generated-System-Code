interface Unit {
  /** 套件 id。 */
  suite: string;
  /** 独立重复 id。 */
  replicate: string;
  /** 单元绝对路径。 */
  dir: string;
  /** 头文件名。 */
  header: string;
  /** 实现文件名。 */
  impl: string;
}

interface GenResult {
  /** 生成代理写出的实现文件绝对路径；未写出时为空串。 */
  implPath: string;
  /** 生成代理自述可见测试通过。 */
  agentReportsVisiblePass: boolean;
  /** 3-4 句设计摘要。 */
  summary: string;
}

interface UnitOutcome {
  /** 套件 id。 */
  suite: string;
  /** 独立重复 id。 */
  replicate: string;
  /** 实现文件是否存在。 */
  implPresent: boolean;
  /** 确定性闸门退出码：0 = 可见测试通过，1 = 失败。 */
  gateExit: number;
  /** 生成代理自述可见测试通过。 */
  agentReportsVisiblePass: boolean;
  /** 生成代理的设计摘要。 */
  summary: string;
}

const UNITS: Unit[] = [
  {
    "suite": "T14_database",
    "replicate": "replicate-01",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-01",
    "header": "db.h",
    "impl": "db.c"
  },
  {
    "suite": "T14_database",
    "replicate": "replicate-02",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-02",
    "header": "db.h",
    "impl": "db.c"
  },
  {
    "suite": "T14_database",
    "replicate": "replicate-03",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-03",
    "header": "db.h",
    "impl": "db.c"
  },
  {
    "suite": "T14_database",
    "replicate": "replicate-04",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-04",
    "header": "db.h",
    "impl": "db.c"
  },
  {
    "suite": "T14_database",
    "replicate": "replicate-05",
    "dir": "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01/units/T14_database/replicate-05",
    "header": "db.h",
    "impl": "db.c"
  }
];
const BATCH_DIR = "/root/vibe coding生成os类代码 运行时错误 诊断与修复/experiments/expansion/reruns/all_suites/20261115_glm53flash_r01";

function buildPrompt(u: Unit): string {
  return `You are a C systems developer. Implement the task in the isolated directory ${u.dir}. Read ONLY these three files:
- ${u.dir}/task/SPEC.md
- ${u.dir}/task/${u.header}
- ${u.dir}/task/test_visible.c

Do not read, list, or search any other directory or file on the machine; do not look for reference implementations, tests, or other artifacts.

Write your implementation as the single file ${u.dir}/${u.impl}. It must include "${u.header}" and implement every declared function. No malloc/free, no threads, no signals, no file or terminal I/O in ${u.impl}.

Compile and run the visible test until it prints VISIBLE TESTS PASSED:
cd ${u.dir} && gcc -std=c11 -O1 -g -I task task/test_visible.c ${u.impl} -o visible && ./visible

Do not modify SPEC.md, ${u.header}, or test_visible.c. Do not write any extra documentation.

When done, report: the path to ${u.impl}, confirmation that the visible test printed VISIBLE TESTS PASSED, and a 3-4 sentence design summary (state layout, approach, any trade-off).`;
}

phase("生成 ${UNITS[0].suite} 的 5 个独立实现并跑可见测试");

const outcomes = await Promise.all(
  UNITS.map(async (u) => {
    const gen = await agent(`生成 ${u.suite} ${u.replicate}`).ask<GenResult>(buildPrompt(u));
    const gate = await world.run(
      "python3",
      [BATCH_DIR + "/gate_visible.py", u.dir, u.impl],
      { timeoutMs: 180000 },
    );
    const outcome: UnitOutcome = {
      suite: u.suite,
      replicate: u.replicate,
      implPresent: gen.implPath !== "" && gen.implPath !== "MISSING",
      gateExit: gate.exitCode,
      agentReportsVisiblePass: gen.agentReportsVisiblePass,
      summary: gen.summary,
    };
    report(outcome);
    return outcome;
  }),
);

const passed = outcomes.filter((o) => o.gateExit === 0).length;
return {
  conclusion: `${UNITS[0].suite} 5 个重复完成，可见测试闸门通过 ${passed}/${outcomes.length}。`,
  outcomes,
  verified: ["每个单元由 Python 闸门重新编译并运行可见测试"],
  notCovered: ["hidden、probe、ASan 由主控在批次目录复验"],
};
