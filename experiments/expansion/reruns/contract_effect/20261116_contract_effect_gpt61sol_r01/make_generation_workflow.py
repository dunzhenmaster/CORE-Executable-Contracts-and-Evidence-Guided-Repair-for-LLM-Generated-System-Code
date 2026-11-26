#!/usr/bin/env python3
"""Emit the A0/A1 generation workflow for the 37 gpt-6.1-sol units."""
import json
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261116_contract_effect_gpt61sol_r01"
matrix = json.loads((BATCH / "units_matrix.json").read_text())
baseline = (P / "rq6/prompts/baseline.md").read_text()
core = (P / "rq6/prompts/core.md").read_text()

records = [{
    "task": u["task"], "arm": u["arm"], "run": u["run"], "dir": u["dir"],
    "hdr": u["hdr"], "impl": u["impl"],
} for u in matrix if u["source"] == "gpt-6.1-sol-generated"]
assert len(records) == 37, len(records)

script = f'''interface GenResult {{
  /** Absolute path of the implementation the agent wrote. */
  path: string;
  /** The last line printed by the visible test. */
  visible: string;
}}

interface Unit {{
  /** Task name (allocator/syscall/concurrency/capability). */
  task: string;
  /** baseline or contract. */
  arm: string;
  /** Independent context id, 1..5. */
  run: number;
  /** Isolated working directory. */
  dir: string;
  /** Header filename. */
  hdr: string;
  /** Implementation filename. */
  impl: string;
}}

const UNITS: Unit[] = {json.dumps(records, ensure_ascii=False, indent=2)};

const BASELINE_TEMPLATE = {json.dumps(baseline, ensure_ascii=False)};
const CORE_TEMPLATE = {json.dumps(core, ensure_ascii=False)};

function fill(template: string, u: Unit): string {{
  return template
    .split("{{DIR}}").join(u.dir)
    .split("{{HDR}}").join(u.hdr)
    .split("{{IMPL}}").join(u.impl);
}}

phase("生成 A0 基线与 A1 契约的 37 个独立实现（GPT 面板补跑）");

const results = await Promise.all(
  UNITS.map(async (u) => {{
    const prompt = fill(u.arm === "contract" ? CORE_TEMPLATE : BASELINE_TEMPLATE, u);
    const r = await agent(`gen-${{u.task}}-${{u.arm}}-run${{u.run}}`).ask<GenResult>(prompt);
    return {{
      task: u.task, arm: u.arm, run: u.run,
      path: r.path, visible: r.visible,
    }};
  }}),
);

const passed = results.filter((r) => r.visible.includes("VISIBLE TESTS PASSED")).length;
return {{
  conclusion: `${{UNITS.length}} 个生成单元返回，${{passed}} 个自报可见测试通过；隐藏闸门由主控在工作流 terminal 后独立复跑。`,
  units: results,
  verified: ["each subagent compiled and ran test_visible.c in its isolated directory"],
  notCovered: ["hidden suite, rng 1..20, probe and ASan are not run inside the workflow"],
}};
'''
out = BATCH / "workflow_generation.ts"
out.write_text(script)
print(out)