#!/usr/bin/env python3
import subprocess, sys

TESTS = ["alignment", "overlap_and_content", "realloc_semantics",
         "free_and_coalesce", "oom_and_reuse", "aligned_lifecycle", "edge_cases"]

impls = sys.argv[1:]
for path in impls:
    tag = path.rstrip("/").split("/")[-1]
    fail_seeds = {}
    crashes = {}          # crash test name -> list of rng seeds
    pass_runs = 0
    rng_seeds = ["default"] + [str(i) for i in range(1, 201)]
    for r in rng_seeds:
        try:
            p = subprocess.run(["stdbuf", "-o0", path] + ([r] if r != "default" else []),
                               capture_output=True, text=True, timeout=15)
            out = p.stdout
            rc = p.returncode
        except subprocess.TimeoutExpired:
            crashes["TIMEOUT"] = crashes.get("TIMEOUT", []) + [r]
            continue
        if rc == -11 or rc == 139:
            n_done = sum(1 for line in out.splitlines() if line.startswith("[PASS]") or line.startswith("[FAIL]"))
            crash_test = TESTS[n_done] if n_done < len(TESTS) else "unknown"
            crashes[crash_test] = crashes.get(crash_test, []) + [r]
            continue
        if rc == 0 and "ALL HIDDEN TESTS PASSED" in out:
            pass_runs += 1
            continue
        for line in out.splitlines():
            if line.startswith("[FAIL]"):
                t = line.split()[1].rstrip(":")
                fail_seeds[t] = fail_seeds.get(t, 0) + 1
    print(f"=== {tag} ===")
    print(f"  clean passes: {pass_runs}/{len(rng_seeds)}")
    for t, n in sorted(fail_seeds.items()):
        print(f"  FAIL {t}: {n} rng-seed(s)")
    for t, seeds in sorted(crashes.items()):
        sample = ",".join(seeds[:6]) + ("..." if len(seeds) > 6 else "")
        print(f"  SEGFAULT {t}: {len(seeds)} rng-seed(s)  [{sample}]")
