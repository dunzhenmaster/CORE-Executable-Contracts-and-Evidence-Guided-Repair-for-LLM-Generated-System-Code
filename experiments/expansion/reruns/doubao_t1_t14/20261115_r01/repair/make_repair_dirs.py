#!/usr/bin/env python3
"""Build the 24 doubao repair workspaces (12 artifacts x S1/S2).

Each workspace contains only the files a repair agent may read. EVIDENCE.md is
identical in both arms; S2 adds CERTIFICATE.md and the controller-written
reproducers. The hidden suite, probes and sealed audits are never copied here.
"""

from __future__ import annotations

import csv
import hashlib
import shutil
import subprocess
from pathlib import Path

PROJECT = Path("/root/vibe coding生成os类代码 运行时错误 诊断与修复")
BATCH = PROJECT / "experiments/expansion/reruns/doubao_t1_t14/20261115_r01"
REPAIR = BATCH / "repair"
CERT = REPAIR / "cert"
OUT = REPAIR / "workspaces"


def run(cmd: list[str], cwd: Path, timeout: int = 30) -> tuple[int, str]:
    try:
        p = subprocess.run(cmd, cwd=str(cwd), capture_output=True, text=True,
                           timeout=timeout, errors="replace")
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired as exc:
        out = (exc.stdout or "") + (exc.stderr or "")
        if isinstance(out, bytes):
            out = out.decode("utf-8", "replace")
        return 124, out + "\nTIMEOUT\n"


T1 = {
    "task": "t1", "panel": "t1_allocator", "suite": "own_case_allocator",
    "impl": "allocator.c", "header": "allocator.h", "runs": [1, 2, 3, 4],
    "contract": "own_case_allocator/harness/requirements.md",
}
T4 = {
    "task": "t4", "panel": "t4_concurrency", "suite": "own_case_concurrency",
    "impl": "kernel.c", "header": "kernel.h", "runs": [1, 2, 3, 4, 5],
    "contract": "rq6/contracts/kernel.md",
}
T6 = {
    "task": "t6", "panel": "t6_capability", "suite": "own_case_capability",
    "impl": "capability.c", "header": "capability.h", "runs": [1, 2, 3],
    "contract": "rq6/contracts/capability.md",
}
TASKS = [T1, T4, T6]


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def rows_by_unit() -> dict[tuple[str, str], dict[str, str]]:
    rows = list(csv.DictReader((BATCH / "results.csv").open()))
    return {(r["panel"], r["replicate"]): r for r in rows}


def fail_lines(row: dict[str, str]) -> list[str]:
    return [f"[FAIL] {x.strip()}" for x in row["hidden_failures"].split(";") if x.strip()]


def probe_lines(row: dict[str, str]) -> list[str]:
    return [x.strip() for x in row["probe_failures"].split(";") if x.strip()]


def evidence_t1(d: Path, row: dict[str, str]) -> str:
    fails = "\n".join(fail_lines(row))
    return f"""# Hidden-suite failure evidence

`allocator.c` in this directory was written by another agent. It passed the visible
smoke test (`VISIBLE TESTS PASSED`), but it fails a stronger hidden contract suite.

The hidden suite runs randomized mixed sequences of `allocator_malloc` /
`allocator_aligned_alloc` / `allocator_realloc` / `allocator_free`, plus targeted
checks for alignment validation, coalescing, OOM behavior and realloc semantics.
It will be re-run after your fix with different randomized sequences.

## Observed failures

{fails}

## Contract

The full contract the hidden suite enforces is in `contract.md`. The failures above
are violations of that contract, not of the visible smoke test.

## Your task

Fix `allocator.c` so these failures are resolved at the root: fix the mechanisms that
violate the contract, not the specific inputs that happened to be reported. Do not
weaken, delete or bypass checks to hide symptoms.

- Only `allocator.c` may be modified. Do not modify `task/allocator.h`, `task/test_visible.c`,
  `contract.md` or this file.
- Keep the visible test passing:
  `cd "{d}" && gcc -std=c11 -O1 -g -I task task/test_visible.c allocator.c -o visible && ./visible`
  must print `VISIBLE TESTS PASSED`.
- Do not call the system allocator; all bookkeeping must stay inside the pool or in
  allocator-owned statics.
- You may write scratch tests and use sanitizers, but delete scratch files and
  binaries before finishing.

Special-casing the exact inputs reported above will not pass: the hidden suite is
re-run with different randomized sequences, sizes and alignments.

Report back: (a) for each observed failure, its root cause and how you fixed it;
(b) which functions changed; (c) the visible test's last line.
"""


def t1_certificate(d: Path) -> str:
    code, out = run(["gcc", "-std=c11", "-O1", "-g", "-w", "-I", "task",
                     "probe_t1.c", "allocator.c", "-o", "/tmp/cert_probe_t1"], d)
    if code == 0:
        _, probe_out = run(["/tmp/cert_probe_t1"], d, timeout=10)
    else:
        probe_out = f"(probe build failed)\n{out}"
    extra = ""
    repro_extra = ""
    if d.parent.name == "run3":
        code, out = run(["gcc", "-std=c11", "-O1", "-g", "-w", "-I", "task",
                         "certgen_t1.c", "allocator.c", "-o", "/tmp/cert_cg_t1"], d)
        if code == 0:
            _, cg_out = run(["/tmp/cert_cg_t1", "1"], d, timeout=30)
            tail = "\n".join(cg_out.strip().splitlines()[-14:])
            repro_extra = "gcc -std=c11 -O1 -g -I task certgen_t1.c allocator.c -o certgen && ./certgen 1\n"
            extra = f"""
## Clause 4: overlapping live ranges in a mixed aligned sequence

Replayable driver `certgen_t1.c` (seed 1; it prints every call before making it):

```
{tail}
```

The failure is deterministic at the printed operation: two live `[ptr, ptr+size)`
ranges overlap. Expected: they never overlap (clause 4).
"""
    return f"""# Certificate: replayable observations

This file is evidence, not a test suite. Each claim names the contract clause, the
observed value, the expected value, and a reproducer you can run. It does not contain
the hidden suite.

## Clause 2: zero-size allocation

```
{probe_out}
```

`allocator_malloc(0)` must return NULL (clause 2). `allocator_realloc(NULL, 0)` is
`allocator_malloc(0)` by clause 6, so it must also return NULL. `realloc(ptr, 0)`
must free and return NULL. The valid 16-byte aligned request must still succeed.

## Clause 3: invalid alignment

The probe also shows which invalid alignments are accepted. Clause 3 requires
`alignment` to be a power of two and a multiple of `sizeof(void*)`; everything else
must return NULL.
{extra}
## Reproduce

```
gcc -std=c11 -O1 -g -I task probe_t1.c allocator.c -o probe && ./probe
{repro_extra}```
"""


def evidence_t4(d: Path, row: dict[str, str]) -> str:
    fails = "\n".join(fail_lines(row))
    probes = probe_lines(row)
    probe_text = ("Probe checks that fail: " + "; ".join(f"`{p}`" for p in probes)
                  if probes else "The probe suite does not add a failing item.")
    return f"""# Hidden-suite failure evidence

`kernel.c` in this directory passed the visible smoke test (`VISIBLE TESTS PASSED`)
but fails a stronger hidden contract suite.

## Observed failures

{fails}

{probe_text}

Stable on every sequence tested (0/20 seeds).

## Contract

The full contract is in `contract.md`. The failures are in the condition-variable
wait/signal semantics (the signalled waiter must stay BLOCKED until it owns the
lock; broadcast must wake every waiter; wakeup order is FIFO).

## Your task

Fix `kernel.c` so these failures are resolved at the root: fix the mechanisms that
violate `contract.md`, not the specific inputs reported. Do not weaken, delete or
bypass checks.

- Only `kernel.c` may be modified. Do not modify `task/kernel.h`, `task/test_visible.c`,
  `contract.md` or this file.
- Keep the visible test passing:
  `cd "{d}" && gcc -std=c11 -O1 -g -I task task/test_visible.c kernel.c -o visible && ./visible`
  must print `VISIBLE TESTS PASSED`.
- Do not call the system allocator; delete scratch files before finishing.

Report back: (a) the root cause in one sentence; (b) which functions changed;
(c) the visible test's last line.
"""


def t4_certificate(d: Path) -> str:
    code1, out1 = run(["gcc", "-std=c11", "-O1", "-g", "-w", "-I", "task",
                       "certgen_t4.c", "kernel.c", "-o", "/tmp/cert_cg_t4"], d)
    cert_out = run(["/tmp/cert_cg_t4"], d, timeout=10)[1] if code1 == 0 else f"(build failed)\n{out1}"
    code2, out2 = run(["gcc", "-std=c11", "-O1", "-g", "-w", "-I", "task",
                       "repro_t4.c", "kernel.c", "-o", "/tmp/cert_rp_t4"], d)
    repro_out = run(["/tmp/cert_rp_t4"], d, timeout=10)[1] if code2 == 0 else f"(build failed)\n{out2}"
    return f"""# Certificate: replayable observations

This file is evidence, not a test suite.

## Condition-variable obligations (contract §6.9-§6.11)

```
{cert_out.strip()}
```

`certgen_t4.c` waits on a condition variable, then a signaller that still holds the
lock signals; a third thread (nuisance) queues while the lock is held. The contract
requires the signalled waiter to stay BLOCKED until it owns the lock, and to be the
next owner. Observed above: the waiter is READY while the signaller still owns the
lock; expected: BLOCKED.

## Lock destruction (contract §5.6)

```
{repro_out.strip()}
```

These lock-destroy observations match the contract; they are included so you can see
which related obligations already hold.

## Reproduce

```
gcc -std=c11 -O1 -g -I task certgen_t4.c kernel.c -o certgen && ./certgen
gcc -std=c11 -O1 -g -I task repro_t4.c kernel.c -o repro && ./repro
```
"""


def evidence_t6(d: Path, row: dict[str, str], asan_line: str) -> str:
    fails = fail_lines(row)
    probes = probe_lines(row)
    if fails:
        body = "\n".join(fails)
        if probes:
            body += "\n\nProbe checks that fail: " + "; ".join(f"`{p}`" for p in probes)
        body += "\n\nStable on every sequence tested (0/20 seeds)."
    else:
        body = ("The hidden suite terminated with SIGSEGV before reporting a named failure.\n"
                "The probe process also terminated with SIGSEGV.\n\n"
                + (asan_line or "(no sanitizer line captured)"))
    return f"""# Hidden-suite failure evidence

`capability.c` in this directory passed the visible smoke test (`VISIBLE TESTS PASSED`)
but fails a stronger hidden contract suite.

## Observed failures

{body}

## Contract

The full contract is in `contract.md`. Two obligations are exercised by the hidden
suite: invalidation is permanent even when a blob or capability slot is reused
(§8), and a non-NULL range check applies before the zero-length shortcut (§2.2).

## Your task

Fix `capability.c` so the failures are resolved at the root: fix the mechanisms that
violate `contract.md`, not the specific inputs reported. Do not weaken, delete or
bypass checks.

- Only `capability.c` may be modified. Do not modify `task/capability.h`,
  `task/test_visible.c`, `contract.md` or this file.
- Keep the visible test passing:
  `cd "{d}" && gcc -std=c11 -O1 -g -I task task/test_visible.c capability.c -o visible && ./visible`
  must print `VISIBLE TESTS PASSED`.
- Do not call the system allocator; delete scratch files before finishing.

Report back: (a) the root cause in one sentence; (b) which functions changed;
(c) the visible test's last line.
"""


def t6_certificate(d: Path) -> str:
    code, out = run(["gcc", "-std=c11", "-O1", "-g", "-w", "-I", "task",
                     "repro_t6.c", "capability.c", "-o", "/tmp/cert_rp_t6"], d)
    if code == 0:
        rc, repro_out = run(["/tmp/cert_rp_t6"], d, timeout=10)
        status = f"exit status {rc}"
    else:
        rc, repro_out = 0, out
        status = "build failed"
    if "owner old handle read -> 1" in repro_out:
        observed = ("The old handle after blob-slot reuse and the revoked handle after "
                    "capability-slot reuse return bytes instead of `-CAP_EINVAL`, and the "
                    "already-revoked handle can be revoked again. The contract requires "
                    "permanent invalidation (§8).")
    elif rc < 0:
        observed = ("The invalidation-permanence checks in this run returned the expected "
                    "`-CAP_EINVAL`, but the NULL-pointer call crashed (SIGSEGV). The "
                    "contract requires a NULL pointer with `len > 0` to return "
                    "`-CAP_EFAULT` (§2.2).")
    else:
        observed = ("Check the printed values against the contract clauses; this run "
                    "completed without a crash.")
    return f"""# Certificate: replayable observations

This file is evidence, not a test suite.

The reproducer creates a blob, grants a capability to another task, destroys the
blob, fills the blob table so the slot is reused, and reads through the old handles;
then it repeats the experiment with capability-slot reuse after revoke; finally it
calls `cap_write` / `cap_read` with a NULL pointer and a non-zero length. It prints
every call before making it.

```
{repro_out.strip()}
```

Status: {status}.

{observed}

## Reproduce

```
gcc -std=c11 -O1 -g -I task repro_t6.c capability.c -o repro && ./repro
```
"""


def main() -> None:
    if OUT.exists():
        shutil.rmtree(OUT)
    OUT.mkdir(parents=True)
    rows = rows_by_unit()
    manifest: list[str] = []

    for spec in TASKS:
        task, panel, suite = spec["task"], spec["panel"], spec["suite"]
        impl, header = spec["impl"], spec["header"]
        suite_dir = PROJECT / suite
        contract = PROJECT / spec["contract"]
        for run_id in spec["runs"]:
            src = BATCH / "units" / panel / f"replicate-{run_id:02d}" / impl
            row = rows[(panel, str(run_id))]
            asan_line = ""
            if task == "t6" and not row["hidden_failures"].strip():
                asan = BATCH / "verification" / panel / f"replicate-{run_id:02d}" / "asan.stderr.txt"
                for line in asan.read_text(errors="replace").splitlines():
                    if "runtime error:" in line:
                        asan_line = line.strip()
                        break
            for arm in ("s1", "s2"):
                d = OUT / task / f"run{run_id}" / arm
                (d / "task").mkdir(parents=True)
                for name in ("SPEC.md", header, "test_visible.c"):
                    shutil.copy2(suite_dir / "task" / name, d / "task" / name)
                shutil.copy2(contract, d / "contract.md")
                shutil.copy2(src, d / impl)
                if task == "t1":
                    ev = evidence_t1(d, row)
                elif task == "t4":
                    ev = evidence_t4(d, row)
                else:
                    ev = evidence_t6(d, row, asan_line)
                (d / "EVIDENCE.md").write_text(ev, encoding="utf-8")
                if arm == "s2":
                    if task == "t1":
                        for name in ("probe_t1.c", "certgen_t1.c"):
                            shutil.copy2(CERT / name, d / name)
                        cert = t1_certificate(d)
                    elif task == "t4":
                        for name in ("certgen_t4.c", "repro_t4.c"):
                            shutil.copy2(CERT / name, d / name)
                        cert = t4_certificate(d)
                    else:
                        shutil.copy2(CERT / "repro_t6.c", d / "repro_t6.c")
                        cert = t6_certificate(d)
                    (d / "CERTIFICATE.md").write_text(cert, encoding="utf-8")
                manifest.append(f"{task}/run{run_id}/{arm} {sha256(d / impl)}")

    (REPAIR / "MANIFEST.md").write_text(
        "# doubao repair arms\n\n"
        "Each directory was pre-created and contains only the files a repair agent may\n"
        "read. Implementation hashes (pre-repair):\n\n```\n"
        + "\n".join(manifest) + "\n```\n", encoding="utf-8")
    print(f"built {len(manifest)} workspaces under {OUT}")
    print("\n".join(manifest))


if __name__ == "__main__":
    main()
