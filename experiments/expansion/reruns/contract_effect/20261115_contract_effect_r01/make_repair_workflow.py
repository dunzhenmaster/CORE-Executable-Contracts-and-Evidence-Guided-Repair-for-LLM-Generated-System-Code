#!/usr/bin/env python3
"""Generate the A2 repair workflow from repair/units.json and repair.md verbatim."""

from __future__ import annotations

import json
from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = PROJECT / "experiments/expansion/reruns/contract_effect/20261115_contract_effect_r01"
UNITS = BATCH / "repair/units.json"
DRAFT = PROJECT / ".zcode/workflow-drafts/contract-effect-repair-doubao.dwf.ts"


def ts_literal(text: str) -> str:
    text = text.replace("\\", "\\\\").replace("`", "\\`").replace("${", "\\${")
    text = text.replace("{DIR}", "${u.dir}")
    text = text.replace("{HDR}", "${u.header}")
    text = text.replace("{IMPL}", "${u.impl}")
    return text


units = json.loads(UNITS.read_text())
prompt = ts_literal((PROJECT / "rq6/prompts/repair.md").read_text())

script = f"""interface Unit {{
  task: string;
  replicate: number;
  dir: string;
  header: string;
  impl: string;
}}

interface UnitStatus {{
  /** Unit id, e.g. T1/replicate-01. */
  unit: string;
  /** Whether the implementation file exists after the ask. */
  present: boolean;
  /** Repair-agent report. */
  report: string;
}}

interface Finding {{
  where: string;
  what: string;
  evidence: string;
  status: "verified";
  severity: "high";
}}

interface WorkflowReport {{
  conclusion: string;
  findings: Finding[];
  units: UnitStatus[];
  verified: string[];
  notCovered: string[];
}}

const units: Unit[] = {json.dumps(units, ensure_ascii=False, indent=2)};

function repairPrompt(u: Unit): string {{
  return `{prompt}`;
}}

phase("用 doubao 修复 A1 闸门失败产物");
const replies = await Promise.all(
  units.map(async (u) => {{
    const reply = await agent(`repair-doubao-${{u.task}}-${{u.replicate}}`, {{
      system:
        "You are a careful C repair engineer working alone in an isolated directory. " +
        "Reproduce the reported failure, fix the root cause, and never special-case the " +
        "reported inputs or weaken a check. If the visible test cannot be made to pass, " +
        "say so plainly instead of claiming a pass.",
    }}).ask(repairPrompt(u));
    return {{ unit: `${{u.task}}/replicate-${{String(u.replicate).padStart(2, "0")}}`, dir: u.dir, impl: u.impl, reply }};
  }}),
);
log(`${{units.length}} 个修复任务已返回，开始核对实现是否写回。`);

phase("核对修复产物是否写回");
const statuses: UnitStatus[] = await Promise.all(
  replies.map(async (r) => {{
    const out = await world.run("test", ["-f", `${{r.dir}}/${{r.impl}}`]);
    return {{ unit: r.unit, present: out.exitCode === 0, report: r.reply.slice(0, 700) }};
  }}),
);

const present = statuses.filter((s) => s.present).length;
const table = [
  "# doubao 契约有效性：A2 修复落盘状态",
  "",
  `${{units.length}} 个 A1 失败产物；${{present}} 个写回了实现。`,
  "",
  "| 单元 | 实现落盘 |",
  "|---|---|",
  ...statuses.map((s) => `| ${{s.unit}} | ${{s.present ? "是" : "否"}} |`),
].join("\\n");
await artifact.markdown("repair-status", table, {{
  title: "A2 修复落盘状态",
  description: `${{units.length}} 个 A1 失败产物中 ${{present}} 个写回了实现；闸门由主控独立复跑。`,
  primary: true,
}});

const report: WorkflowReport = {{
  conclusion:
    `${{units.length}} 个 A1 失败产物中 ${{present}} 个写回了修复实现。完整闸门由主控独立复跑。`,
  findings: statuses
    .filter((s) => !s.present)
    .map((s) => ({{
      where: s.unit,
      what: "修复 agent 没有留下实现文件",
      evidence: "world.run test -f 返回非零",
      status: "verified",
      severity: "high",
    }})),
  units: statuses,
  verified: ["每个单元的 world.run test -f 检查"],
  notCovered: ["hidden / probe / ASan 由主控在冻结后运行", "只做 1 轮修复，不做第二轮"],
}};

return report;
"""

DRAFT.write_text(script)
print(f"wrote {DRAFT} ({len(script)} bytes), units={len(units)}")
