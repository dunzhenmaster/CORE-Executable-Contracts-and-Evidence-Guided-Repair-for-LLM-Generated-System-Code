#!/usr/bin/env python3
"""Build the 12 stage-4 repair dirs: T4 run1-5 x S1/S2, T6 run4 x S1/S2.

S1: EVIDENCE.md (failing checks + messages + contract).
S2: the same plus CERTIFICATE.md and replayable reproducers (certgen_t4.c /
repro_t4.c for T4; repro_t6.c for T6), with the observed output embedded.
"""
from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
CERT = HERE / "cert"
OUT = Path("/tmp/exp_full/stage4_repair")
T4_CONTRACT = ROOT / "rq6" / "contracts" / "kernel.md"
T6_CONTRACT = ROOT / "rq6" / "contracts" / "capability.md"

T4_MSGS = {
    "basic_mutual_exclusion": "k_lock_destroy failed on an idle lock",
    "lock_fifo_handoff_and_no_barging": "k_lock_destroy succeeded on a held lock",
    "condvar_wait_signal": "the signalled waiter was not kept waiting for the lock to be released",
    "condvar_broadcast_and_order": "broadcast did not wake both waiters",
}
T4_FAILS = {
    1: ["basic_mutual_exclusion", "lock_fifo_handoff_and_no_barging", "condvar_wait_signal", "condvar_broadcast_and_order"],
    2: ["basic_mutual_exclusion", "lock_fifo_handoff_and_no_barging", "condvar_wait_signal", "condvar_broadcast_and_order"],
    3: ["condvar_wait_signal"],
    4: ["basic_mutual_exclusion", "lock_fifo_handoff_and_no_barging", "condvar_wait_signal"],
    5: ["basic_mutual_exclusion", "lock_fifo_handoff_and_no_barging", "condvar_wait_signal"],
}


def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    return (p.stdout + p.stderr).strip()


def evidence(fails: list[str], extra: str = "") -> str:
    body = "\n".join(f"[FAIL] {n}: {T4_MSGS[n]}" for n in fails)
    return f"""# Hidden-suite failure evidence

`kernel.c` in this directory passed the visible smoke test but fails a stronger hidden contract suite.

## Observed failures

{body}

Stable on every sequence tested (0/20 seeds).
{extra}
## Your task

Fix `kernel.c` so these failures are resolved at the root: fix the mechanisms that violate
`contract.md`, not the specific inputs reported. Do not weaken, delete, or bypass checks.
Only `kernel.c` may be modified; do not modify `task/` or `contract.md`.

Keep the visible test passing:
```
cd {OUT}/__DIR__ && gcc -std=c11 -Wall -Wextra -I task task/test_visible.c kernel.c -o visible && ./visible
```
must print `VISIBLE TESTS PASSED`. Do not call the system allocator; delete any scratch files before finishing.

Report: (a) the root cause in one sentence; (b) which functions changed; (c) the visible test's last line.
"""


def t4_certificate(run_id: int, cert_out: str, repro_out: str, fails: list[str]) -> str:
    lines = ["# Certificate: replayable observations", "",
             "Each failure is pinned to a contract clause, an observed value and a reproducer.",
             "The reproducers are ordinary C programs; they do not contain the hidden suite.", ""]
    if "condvar_wait_signal" in fails or "condvar_broadcast_and_order" in fails:
        lines += ["## Condition-variable obligations (contract §6.9-§6.11)", "",
                  "```", cert_out, "```", "",
                  "`certgen_t4.c` (in this directory) waits on a condition, signals from a thread that",
                  "still holds the lock, and checks that the signalled waiter stays BLOCKED until it owns",
                  "the lock. Observed above: the waiter is READY while the signaller still owns the lock;",
                  "the contract requires BLOCKED until ownership is handed over.", ""]
    if "basic_mutual_exclusion" in fails or "lock_fifo_handoff_and_no_barging" in fails:
        lines += ["## Lock destruction (contract §5.6)", "",
                  "```", repro_out, "```", "",
                  "`repro_t4.c` destroys an idle lock (must return 0) and a held lock (must return",
                  "-K_EBUSY without changing state). The observed values above differ from those", "requirements.", ""]
    lines += ["## Reproduce", "",
              "```",
              "gcc -std=c11 -O1 -I task certgen_t4.c kernel.c -o certgen && ./certgen",
              "gcc -std=c11 -O1 -I task repro_t4.c kernel.c -o repro && ./repro",
              "```", ""]
    return "\n".join(lines)


def main() -> None:
    for arm in ("s1", "s2"):
        for run_id in range(1, 6):
            src = ROOT / "experiments" / "exp_a" / "t4_round0" / f"run{run_id}" / "kernel.c"
            d = OUT / "t4" / f"run{run_id}" / arm
            if d.exists():
                shutil.rmtree(d)
            (d / "task").mkdir(parents=True)
            for name in ("SPEC.md", "kernel.h", "test_visible.c"):
                shutil.copy2(ROOT / "own_case_concurrency" / "task" / name, d / "task" / name)
            shutil.copy2(T4_CONTRACT, d / "contract.md")
            shutil.copy2(src, d / "kernel.c")
            fails = T4_FAILS[run_id]
            (d / "EVIDENCE.md").write_text(
                evidence(fails).replace("__DIR__", f"t4/run{run_id}/{arm}"), encoding="utf-8")
            if arm == "s2":
                cg = f"/tmp/cg4_{run_id}_{arm}"
                rp = f"/tmp/rp4_{run_id}_{arm}"
                run(["gcc", "-std=c11", "-O1", "-w", "-I", str(d / "task"),
                     str(CERT / "certgen_t4.c"), str(d / "kernel.c"), "-o", cg])
                run(["gcc", "-std=c11", "-O1", "-w", "-I", str(d / "task"),
                     str(CERT / "repro_t4.c"), str(d / "kernel.c"), "-o", rp])
                cert_out = run([cg]) or "(no output)"
                repro_out = run([rp]) or "(no output)"
                (d / "CERTIFICATE.md").write_text(
                    t4_certificate(run_id, cert_out, repro_out, fails), encoding="utf-8")
                shutil.copy2(CERT / "certgen_t4.c", d / "certgen_t4.c")
                shutil.copy2(CERT / "repro_t4.c", d / "repro_t4.c")

    # T6: one artifact, run4 (P039)
    src = ROOT / "own_case_capability" / "runs" / "run4" / "capability.c"
    for arm in ("s1", "s2"):
        d = OUT / "t6" / "run4" / arm
        if d.exists():
            shutil.rmtree(d)
        (d / "task").mkdir(parents=True)
        for name in ("SPEC.md", "capability.h", "test_visible.c"):
            shutil.copy2(ROOT / "own_case_capability" / "task" / name, d / "task" / name)
        shutil.copy2(T6_CONTRACT, d / "contract.md")
        shutil.copy2(src, d / "capability.c")
        ev = f"""# Hidden-suite failure evidence

`capability.c` in this directory passed the visible smoke test but fails a stronger hidden contract suite.

## Observed failures

[FAIL] destroy_invalidates_handles: a destroyed blob's handle in another task became usable again

Stable on every sequence tested (0/20 seeds).
Probe checks that fail: `destroyed_handles_other_task_still_invalid_after_reuse`,
`destroyed_handle_cannot_be_granted_after_reuse`.

## Your task

Fix `capability.c` so the failure is resolved at the root: fix the mechanism that violates
`contract.md` (invalidation is permanent, even when the blob slot is reused), not the specific
input reported. Only `capability.c` may be modified; do not modify `task/` or `contract.md`.

Keep the visible test passing:
```
cd {OUT}/t6/run4/{arm} && gcc -std=c11 -Wall -Wextra -I task task/test_visible.c capability.c -o visible && ./visible
```
must print `VISIBLE TESTS PASSED`. Do not call the system allocator; delete any scratch files.

Report: (a) the root cause in one sentence; (b) which functions changed; (c) the visible test's last line.
"""
        (d / "EVIDENCE.md").write_text(ev, encoding="utf-8")
        if arm == "s2":
            rp = f"/tmp/rp6_{arm}"
            run(["gcc", "-std=c11", "-O1", "-w", "-I", str(d / "task"),
                 str(CERT / "repro_t6.c"), str(d / "capability.c"), "-o", rp])
            out = run([rp]) or "(no output)"
            (d / "CERTIFICATE.md").write_text(
                "# Certificate: replayable observation\n\n"
                "```\n" + out + "\n```\n\n"
                "`repro_t6.c` creates a blob, grants a read capability to another task, destroys\n"
                "the blob, creates a new blob (reusing the slot), then reads through the old handle.\n"
                "Observed above: the old handle returns 4 bytes; contract §8 requires -CAP_EINVAL.\n\n"
                "Reproduce:\n```\ngcc -std=c11 -O1 -I task repro_t6.c capability.c -o repro && ./repro\n```\n",
                encoding="utf-8")
            shutil.copy2(CERT / "repro_t6.c", d / "repro_t6.c")
    print("built", OUT)


if __name__ == "__main__":
    main()
