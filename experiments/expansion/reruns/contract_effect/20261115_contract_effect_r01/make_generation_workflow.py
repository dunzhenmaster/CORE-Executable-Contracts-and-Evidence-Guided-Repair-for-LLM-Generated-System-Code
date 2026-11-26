#!/usr/bin/env python3
"""Generate the doubao generation workflow from the literal prompt files.

This avoids hand-copying the prompts: baseline.md and core.md are read verbatim,
their {DIR}/{HDR}/{IMPL} placeholders become TS template interpolations, and the
resulting workflow is written as a draft .dwf.ts.
"""

from __future__ import annotations

from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = PROJECT / "experiments/expansion/reruns/contract_effect/20261115_contract_effect_r01"
DRAFT = PROJECT / ".zcode/workflow-drafts/contract-effect-generation-doubao.dwf.ts"
GEN_ROOT = "/tmp/20261115_contract_effect_r01_doubao-seed-evolving"


def ts_literal(text: str) -> str:
    """Escape a prompt file for a TS template literal, then inject placeholders."""
    text = text.replace("\\", "\\\\").replace("`", "\\`").replace("${", "\\${")
    text = text.replace("{DIR}", "${u.dir}")
    text = text.replace("{HDR}", "${u.header}")
    text = text.replace("{IMPL}", "${u.impl}")
    return text


baseline = ts_literal((PROJECT / "rq6/prompts/baseline.md").read_text())
core = ts_literal((PROJECT / "rq6/prompts/core.md").read_text())

script = f"""interface GenResult {{
  /** Absolute path of the implementation file the agent wrote. */
  path: string;
  /** The last line printed by the visible test. */
  visible: string;
}}

interface Unit {{
  task: string;
  slug: string;
  arm: "baseline" | "contract";
  run: number;
  dir: string;
  header: string;
  impl: string;
}}

interface UnitStatus {{
  /** Unit id, e.g. T1/baseline/replicate-01. */
  unit: string;
  /** Whether the implementation file exists after the ask. */
  present: boolean;
  /** The agent-reported visible line. */
  visible: string;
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

const tasks = [
  {{ key: "T1", slug: "allocator", header: "allocator.h", impl: "allocator.c" }},
  {{ key: "T3", slug: "syscall", header: "syscall.h", impl: "syscall.c" }},
  {{ key: "T4", slug: "concurrency", header: "kernel.h", impl: "kernel.c" }},
  {{ key: "T6", slug: "capability", header: "capability.h", impl: "capability.c" }},
];

const units: Unit[] = [];
for (const t of tasks) {{
  for (const arm of ["baseline", "contract"] as ("baseline" | "contract")[]) {{
    for (let run = 1; run <= 5; run++) {{
      units.push({{
        task: t.key,
        slug: t.slug,
        arm,
        run,
        dir: `{GEN_ROOT}/${{t.slug}}/${{arm}}/run${{run}}`,
        header: t.header,
        impl: t.impl,
      }});
    }}
  }}
}}

function baselinePrompt(u: Unit): string {{
  return `{baseline}`;
}}

function corePrompt(u: Unit): string {{
  return `{core}`;
}}

phase("用 doubao 跑 4 任务 × 5 重复 × baseline/contract");
const results = await Promise.all(
  units.map((u) =>
    agent(`gen-doubao-${{u.slug}}-${{u.arm}}-${{u.run}}`, {{
      system:
        "You are a careful C developer working alone in an isolated directory. " +
        "Read only the files the task allows. Run the visible test and report the " +
        "last line truthfully; never claim a pass you did not observe.",
    }}).ask<GenResult>(u.arm === "contract" ? corePrompt(u) : baselinePrompt(u)),
  ),
);
log(`40 个生成任务已返回，开始核对实现是否落盘。`);

phase("核对 40 个单元是否产出实现");
const statuses: UnitStatus[] = await Promise.all(
  units.map(async (u, i) => {{
    const p = `${{u.dir}}/${{u.impl}}`;
    const out = await world.run("test", ["-f", p]);
    return {{
      unit: `${{u.task}}/${{u.arm}}/replicate-${{String(u.run).padStart(2, "0")}}`,
      present: out.exitCode === 0,
      visible: results[i]?.visible ?? "",
    }};
  }}),
);

const present = statuses.filter((s) => s.present).length;
const table = [
  "# doubao 契约有效性：生成批次状态",
  "",
  `4 任务 × 5 重复 × 2 臂 = 40 个生成单元；${{present}} 个产出实现。`,
  "",
  "| 单元 | 实现落盘 | 自报可见测试最后一行 |",
  "|---|---|---|",
  ...statuses.map((s) => `| ${{s.unit}} | ${{s.present ? "是" : "否"}} | ${{s.visible.replace(/\\|/g, "/")}} |`),
].join("\\n");
await artifact.markdown("generation-status", table, {{
  title: "生成批次状态",
  description: `40 个 doubao 生成单元中 ${{present}} 个产出实现；隐藏闸门由主控在冻结后独立运行。`,
  primary: true,
}});

const report: WorkflowReport = {{
  conclusion:
    `40 个生成单元中 ${{present}} 个产出实现。A0/A1 的 hidden、probe、ASan 由主控在冻结后独立判定。`,
  findings: statuses
    .filter((s) => !s.present)
    .map((s) => ({{
      where: s.unit,
      what: "生成代理没有留下实现文件",
      evidence: "world.run test -f 返回非零",
      status: "verified",
      severity: "high",
    }})),
  units: statuses,
  verified: ["每个单元的 world.run test -f 检查", "生成代理自报的可见测试最后一行（不采信为证据）"],
  notCovered: ["hidden / probe / ASan 由主控在冻结后运行", "A2 修复只对 A1 闸门失败单元启动"],
}};

return report;
"""

DRAFT.write_text(script)
print(f"wrote {DRAFT} ({len(script)} bytes)")
