#!/usr/bin/env python3
"""Emit the A2 repair workflow for the A1 failures (one fresh actor per unit)."""
import json
from pathlib import Path

P = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = P / "experiments/expansion/reruns/contract_effect/20261115_contract_effect_glm53flash_r01"
TASKS = {
    "allocator": {"hdr": "allocator.h", "impl": "allocator.c"},
    "syscall": {"hdr": "syscall.h", "impl": "syscall.c"},
    "concurrency": {"hdr": "kernel.h", "impl": "kernel.c"},
    "capability": {"hdr": "capability.h", "impl": "capability.c"},
}
units = json.loads((BATCH / "repair_units.json").read_text())
template = (P / "rq6/prompts/repair.md").read_text()

records = [{
    "task": u["task"],
    "replicate": u["replicate"],
    "dir": u["repair_dir"],
    "hdr": TASKS[u["task"]]["hdr"],
    "impl": TASKS[u["task"]]["impl"],
} for u in units]

script = f'''interface RepairResult {{
  /** One sentence naming the root cause. */
  rootCause: string;
  /** Functions that were changed. */
  functions: string;
  /** The last line printed by the visible test. */
  visible: string;
}}

interface Unit {{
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
}}

const UNITS: Unit[] = {json.dumps(records, ensure_ascii=False, indent=2)};
const REPAIR_TEMPLATE = {json.dumps(template, ensure_ascii=False)};

function fill(t: string, u: Unit): string {{
  return t
    .split("{{DIR}}").join(u.dir)
    .split("{{HDR}}").join(u.hdr)
    .split("{{IMPL}}").join(u.impl);
}}

phase("修复契约臂未通过隐藏闸门的实现（A2）");

const results = await Promise.all(
  UNITS.map(async (u) => {{
    const r = await agent(`repair-${{u.task}}-run${{u.replicate}}`).ask<RepairResult>(fill(REPAIR_TEMPLATE, u));
    return {{
      task: u.task, replicate: u.replicate,
      rootCause: r.rootCause, functions: r.functions, visible: r.visible,
    }};
  }}),
);

const passed = results.filter((r) => r.visible.includes("VISIBLE TESTS PASSED")).length;
return {{
  conclusion: `${{UNITS.length}} 个修复单元返回，${{passed}} 个自报可见测试仍通过；A2 隐藏闸门由主控独立复跑。`,
  units: results,
  verified: ["each repair agent recompiled and ran the visible test in its workspace"],
  notCovered: ["hidden suite, probe and ASan are not run inside the workflow"],
}};
'''
out = BATCH / "workflow_repair.ts"
out.write_text(script)
print(out)
