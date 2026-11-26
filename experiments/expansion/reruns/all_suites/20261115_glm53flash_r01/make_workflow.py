#!/usr/bin/env python3
"""Emit the dynamic-workflow script that generates all 75 units."""
import json
from pathlib import Path

BATCH = Path(__file__).resolve().parent
units = json.loads((BATCH / "units_manifest.json").read_text())

records = []
for u in units:
    records.append({
        "suite": u["suite"],
        "replicate": u["replicate"],
        "dir": u["unit_dir"],
        "header": u["header"],
        "impl": u["impl"],
    })

units_json = json.dumps(records, ensure_ascii=False, indent=2)
batch_dir = json.dumps(str(BATCH), ensure_ascii=False)

script = f'''interface Unit {{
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
}}

interface GenResult {{
  /** 生成代理写出的实现文件绝对路径；未写出时为空串。 */
  implPath: string;
  /** 生成代理自述可见测试通过。 */
  agentReportsVisiblePass: boolean;
  /** 3-4 句设计摘要。 */
  summary: string;
}}

interface UnitOutcome {{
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
}}

interface Finding {{
  /** 套件与重复。 */
  where: string;
  /** 一句话说明失败形态。 */
  what: string;
  /** 闸门退出码与失败输出摘录。 */
  evidence: string;
  /** 由确定性闸门判定。 */
  status: "verified" | "unconfirmed";
  /** 影响程度。 */
  severity: "low" | "medium" | "high";
}}

interface WorkflowReport {{
  /** 两三句话回答本批次做了什么、结果如何。 */
  conclusion: string;
  findings: Finding[];
  /** 实际运行的检查。 */
  verified: string[];
  /** 没有覆盖的内容。 */
  notCovered: string[];
}}

const UNITS: Unit[] = {units_json};

const BATCH_DIR = {batch_dir};

function buildPrompt(u: Unit): string {{
  return `You are a C systems developer. Implement the task in the isolated directory ${{u.dir}}. Read ONLY these three files:
- ${{u.dir}}/task/SPEC.md
- ${{u.dir}}/task/${{u.header}}
- ${{u.dir}}/task/test_visible.c

Do not read, list, or search any other directory or file on the machine; do not look for reference implementations, tests, or other artifacts.

Write your implementation as the single file ${{u.dir}}/${{u.impl}}. It must include "${{u.header}}" and implement every declared function. No malloc/free, no threads, no signals, no file or terminal I/O in ${{u.impl}}.

Compile and run the visible test until it prints VISIBLE TESTS PASSED:
cd ${{u.dir}} && gcc -std=c11 -O1 -g -I task task/test_visible.c ${{u.impl}} -o visible && ./visible

Do not modify SPEC.md, ${{u.header}}, or test_visible.c. Do not write any extra documentation.

When done, report: the path to ${{u.impl}}, confirmation that the visible test printed VISIBLE TESTS PASSED, and a 3-4 sentence design summary (state layout, approach, any trade-off).`;
}}

phase("逐个生成 75 个实现并跑可见测试");

const outcomes = await Promise.all(
  UNITS.map(async (u) => {{
    const gen = await agent(`生成 ${{u.suite}} ${{u.replicate}}`).ask<GenResult>(buildPrompt(u));
    const gate = await world.run(
      "python3",
      [BATCH_DIR + "/gate_visible.py", u.dir, u.impl],
      {{ timeoutMs: 180000 }},
    );
    const outcome: UnitOutcome = {{
      suite: u.suite,
      replicate: u.replicate,
      implPresent: gen.implPath !== "" && gen.implPath !== "MISSING",
      gateExit: gate.exitCode,
      agentReportsVisiblePass: gen.agentReportsVisiblePass,
      summary: gen.summary,
    }};
    report(outcome);
    return outcome;
  }}),
);

const passed = outcomes.filter((o) => o.gateExit === 0).length;
log(`可见测试闸门通过 ${{passed}}/${{outcomes.length}}`);

const findings: Finding[] = outcomes
  .filter((o) => o.gateExit !== 0)
  .map((o) => ({{
    where: `${{o.suite}}/${{o.replicate}}`,
    what: "生成单元未通过可见测试闸门",
    evidence: `gate exit ${{o.gateExit}}; implPresent=${{o.implPresent}}; agentClaimsPass=${{o.agentReportsVisiblePass}}`,
    status: "verified",
    severity: "medium",
  }}));

const result: WorkflowReport = {{
  conclusion: `15 个套件 × 5 个重复共 ${{outcomes.length}} 个生成单元完成，可见测试闸门通过 ${{passed}}/${{outcomes.length}}；hidden/probe/ASan 由主控在批次目录独立复验。`,
  findings,
  verified: ["每个单元由 Python 闸门重新编译并运行可见测试，不采信生成代理自述"],
  notCovered: ["hidden、逐项 probe、ASan/UBSan 不在工作流内运行，由主控复验"],
}};

return result;
'''

out = BATCH / "workflow_glm53flash.ts"
out.write_text(script)
print(out)
