#!/usr/bin/env python3
"""Experiment B pilot: ordinary model-based stateful testing vs the CORE obligation.

Drives a real capability-manager artifact through ctypes with a step-wise model
of the contract (task/capability/blob, rights, ranges, invalidation), under a
fixed API-call budget (one call per operation).

Modes differ only in the observation vocabulary for retired handles:

  plain        - dead handles are dropped; only live capabilities are exercised.
  strong-caller- after cap_blob_destroy, only the caller's own handle is checked
                 immediately (the "my handle is dead" test).
  strong-all   - after cap_blob_destroy, every handle on that blob, in every
                 task, is checked immediately (the "all grantees lose access" test).
  strong-late  - retired handles are retained and exercised at random later
                 points, including after the blob table changed (the
                 "invalid after reuse" obligation).

The reference implementation must be clean in every mode; otherwise the tester's
own model is wrong and the comparison is void.

Usage: python3 stateful_fuzz.py <artifact.so> <mode> <seed> <budget>
"""
from __future__ import annotations

import ctypes
import json
import random
import sys

TASKS, BLOBS, CAPS, BYTES = 6, 8, 8, 256
READ, WRITE, GRANT = 1, 2, 4
EPERM, EINVAL, ENOSPC, EFAULT = 1, 2, 3, 4


class Cap:
    def __init__(self, lib):
        lib.cap_init.restype = ctypes.c_int
        lib.cap_task_create.restype = ctypes.c_int
        lib.cap_blob_create.argtypes = [ctypes.c_int, ctypes.c_ulong]
        lib.cap_blob_create.restype = ctypes.c_int
        lib.cap_blob_destroy.argtypes = [ctypes.c_int, ctypes.c_int]
        lib.cap_blob_destroy.restype = ctypes.c_int
        lib.cap_blob_size.argtypes = [ctypes.c_int, ctypes.c_int]
        lib.cap_blob_size.restype = ctypes.c_ulong
        lib.cap_rights.argtypes = [ctypes.c_int, ctypes.c_int]
        lib.cap_rights.restype = ctypes.c_int
        lib.cap_read.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_ulong,
                                 ctypes.c_void_p, ctypes.c_ulong]
        lib.cap_read.restype = ctypes.c_long
        lib.cap_write.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_ulong,
                                  ctypes.c_void_p, ctypes.c_ulong]
        lib.cap_write.restype = ctypes.c_long
        lib.cap_grant.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int]
        lib.cap_grant.restype = ctypes.c_int
        lib.cap_revoke.argtypes = [ctypes.c_int, ctypes.c_int]
        lib.cap_revoke.restype = ctypes.c_int
        self.lib = lib

    def call(self, fn, *args):
        return getattr(self.lib, fn)(*args)


class Model:
    """Step-wise contract model. Handles are opaque keys."""

    def __init__(self):
        self.tasks = []
        self.blobs = {}      # blob id -> {size, owner, alive}
        self.caps = {}       # (task, handle) -> {blob, rights, parent, alive}
        self.written = {}     # blob id -> bytearray (1 = a successful write covered it)
        self.data = {}        # blob id -> bytearray (shadow of written bytes)
        self.next_blob = 0

    def new_task(self):
        for t in range(TASKS):
            if t not in self.tasks:
                self.tasks.append(t)
                return t
        return -1

    def live_caps(self, task=None):
        return [(t, h) for (t, h), c in self.caps.items()
                if c["alive"] and (task is None or t == task)]

    def caps_on(self, blob):
        return [(t, h) for (t, h), c in self.caps.items()
                if c["alive"] and c["blob"] == blob]

    def derived(self, root):
        out, frontier = set(), {root}
        while frontier:
            cur = frontier.pop()
            for key, c in self.caps.items():
                if c["alive"] and c["parent"] == cur and key not in out:
                    out.add(key)
                    frontier.add(key)
        return out


def run(so_path: str, mode: str, seed: int, budget: int, trace_limit: int = 24):
    lib = ctypes.CDLL(so_path)
    cap = Cap(lib)
    rng = random.Random(seed)
    cap.call("cap_init")
    m = Model()
    buf = ctypes.create_string_buffer(BYTES)
    trace = []
    calls = 0
    dead = []            # (task, handle, blob) retired handles (strong-late)
    violations = []

    def record(op):
        trace.append(f"{calls}: {op}")
        if len(trace) > trace_limit:
            trace.pop(0)

    def violation(kind, msg, fatal=True):
        violations.append({"kind": kind, "calls": calls, "msg": msg})
        return {"failed": True, "fatal": fatal, "clean": False, "calls": calls,
                "violations": violations, "n_violations": len(violations),
                "trace": list(trace)}

    def check_retired(handles, blob):
        """A retired handle must be a bad handle (-EINVAL) in every later call."""
        for (t, h) in handles:
            r = cap.call("cap_read", t, h, 0, buf, 4)
            if r != -EINVAL:
                return violation(
                    "stale_revival" if r >= 0 else "stale_wrong_error",
                    f"retired handle (task={t}, h={h}) returned {r}, not -EINVAL")
        return None

    t0 = m.new_task()
    if t0 != cap.call("cap_task_create"):
        return violation("setup", "cap_task_create mismatch")

    while calls < budget:
        op = rng.choices(["create", "grant", "destroy", "read", "write", "revoke",
                          "meta", "stale"],
                         weights=[3, 3, 2, 3, 3, 1, 1,
                                  (2 if mode == "strong-late" else 0)])[0]
        calls += 1
        if op == "create":
            t = rng.choice(m.tasks)
            size = rng.choice([1, 4, 8, 16, 64, 256, 0, 257, 100])
            record(f"create task={t} size={size}")
            h = cap.call("cap_blob_create", t, size)
            alive_blobs = sum(1 for b in m.blobs.values() if b["alive"])
            valid = (1 <= size <= BYTES and alive_blobs < BLOBS
                     and len(m.live_caps(t)) < CAPS)
            if valid:
                if h < 0:
                    # Non-fatal: a zombie slot from an earlier invalidation bug can
                    # exhaust the table without changing the model's view.
                    violation("capacity_mismatch",
                              f"cap_blob_create failed with caps={len(m.live_caps(t))}, "
                              f"blobs={alive_blobs}", fatal=False)
                    continue
                bid = m.next_blob
                m.next_blob += 1
                m.blobs[bid] = {"size": size, "owner": t, "alive": True}
                m.written[bid] = bytearray(size)
                m.data[bid] = bytearray(size)
                m.caps[(t, h)] = {"blob": bid, "rights": READ | WRITE | GRANT,
                                  "parent": None, "alive": True}
            elif h >= 0:
                return violation("illegal_create", "cap_blob_create accepted an invalid request")
        elif op == "grant":
            live = m.live_caps()
            if not live:
                continue
            src = rng.choice(live)
            to = rng.choice(m.tasks)
            rights = rng.choice([1, 2, 3, 4, 5, 6, 7, 0, 8])
            record(f"grant src={src} to={to} rights={rights}")
            h = cap.call("cap_grant", src[0], src[1], to, rights)
            sc = m.caps[src]
            if rights <= 0 or rights & ~7:
                expect = EINVAL
            elif not (sc["rights"] & GRANT):
                expect = EPERM
            elif rights & ~sc["rights"]:
                expect = EPERM
            elif len(m.live_caps(to)) >= CAPS:
                expect = ENOSPC
            else:
                expect = None
            if expect is None:
                if h < 0:
                    violation("capacity_mismatch",
                              "cap_grant failed although the model expected room", fatal=False)
                    continue
                m.caps[(to, h)] = {"blob": sc["blob"], "rights": rights,
                                   "parent": src, "alive": True}
            elif (expect is not None and (-h if h < 0 else None) != expect):
                got = -h if h < 0 else None
                return violation("wrong_error", f"cap_grant returned {got}, model says {expect}")
        elif op == "destroy":
            live = m.live_caps()
            if not live:
                continue
            key = rng.choice(live)
            c = m.caps[key]
            owner = m.blobs[c["blob"]]["owner"]
            record(f"destroy caller={key} owner={owner}")
            r = cap.call("cap_blob_destroy", key[0], key[1])
            if key[0] != owner:
                if r != -EPERM:
                    return violation("privilege", "a non-owner destroyed a blob")
            else:
                if r != 0:
                    return violation("wrong_error", "the owner could not destroy the blob")
                doomed = m.caps_on(c["blob"])
                for k2 in doomed:
                    m.caps[k2]["alive"] = False
                m.blobs[c["blob"]]["alive"] = False
                if mode == "strong-caller":
                    res = check_retired([key], c["blob"])
                    if res:
                        return res
                elif mode == "strong-all":
                    res = check_retired(doomed, c["blob"])
                    if res:
                        return res
                elif mode == "strong-late":
                    dead.extend((k2[0], k2[1], c["blob"]) for k2 in doomed)
        elif op in ("read", "write"):
            live = m.live_caps()
            if not live:
                continue
            key = rng.choice(live)
            c = m.caps[key]
            size = m.blobs[c["blob"]]["size"]
            has_right = bool(c["rights"] & (READ if op == "read" else WRITE))
            if has_right:
                off = rng.choice([0, 1, size // 2, size - 1 if size else 0, size,
                                  size + 1, rng.randrange(0, size + 2)])
                ln = rng.choice([0, 1, 4, 8, size, size + 1,
                                 rng.randrange(0, min(size, 16) + 1)])
            else:
                off, ln = 0, min(4, size)   # isolate the missing right
            record(f"{op} cap={key} off={off} len={ln}")
            if op == "read":
                ctypes.memset(buf, 0, BYTES)
                r = cap.call("cap_read", key[0], key[1], off, buf, ln)
            else:
                for i in range(BYTES):
                    buf[i] = (calls * 7 + i) & 0xFF
                r = cap.call("cap_write", key[0], key[1], off, buf, ln)
            if not has_right:
                want = -EPERM
            elif off > size or ln > size - off:
                want = -EFAULT
            else:
                want = ln
            if r != want:
                return violation("wrong_ret", f"{op} returned {r}, model says {want}")
            if op == "write" and want > 0:
                for i in range(ln):
                    m.written[c["blob"]][off + i] = 1
                    m.data[c["blob"]][off + i] = (calls * 7 + i) & 0xFF
            if op == "read" and want > 0:
                for i in range(ln):
                    if m.written[c["blob"]][off + i] and buf.raw[i] != m.data[c["blob"]][off + i]:
                        return violation(
                            "data_mismatch",
                            f"cap_read returned 0x{buf.raw[i]:02x} at {off + i}, shadow "
                            f"has 0x{m.data[c['blob']][off + i]:02x}")
        elif op == "revoke":
            live = m.live_caps()
            if not live:
                continue
            key = rng.choice(live)
            record(f"revoke cap={key}")
            r = cap.call("cap_revoke", key[0], key[1])
            if r != 0:
                return violation("wrong_error", "cap_revoke failed on a valid capability")
            doomed = m.derived(key)
            for k2 in doomed:
                m.caps[k2]["alive"] = False
            if mode == "strong-late":
                dead.extend((k2[0], k2[1], m.caps[k2]["blob"]) for k2 in doomed)
        elif op == "meta":
            live = m.live_caps()
            if not live:
                continue
            key = rng.choice(live)
            c = m.caps[key]
            size = m.blobs[c["blob"]]["size"]
            record(f"meta cap={key}")
            got_size = cap.call("cap_blob_size", key[0], key[1])
            got_rights = cap.call("cap_rights", key[0], key[1])
            if got_size != size:
                return violation("wrong_meta", f"cap_blob_size returned {got_size}, model says {size}")
            if got_rights != c["rights"]:
                return violation("wrong_meta",
                                 f"cap_rights returned {got_rights}, model says {c['rights']}")
        else:  # stale (strong-late only)
            if not dead:
                continue
            candidates = [d for d in dead
                          if not m.caps.get((d[0], d[1]), {}).get("alive")]
            if not candidates:
                continue
            t, h, bid = rng.choice(candidates)
            record(f"stale read task={t} h={h} (blob {bid})")
            r = cap.call("cap_read", t, h, 0, buf, 4)
            if r != -EINVAL:
                return violation("stale_revival" if r >= 0 else "stale_wrong_error",
                                 f"retired handle (task={t}, h={h}) returned {r}, not -EINVAL")
    return {"failed": bool(violations), "fatal": False, "clean": not violations,
            "calls": calls, "violations": violations, "trace": list(trace)}


if __name__ == "__main__":
    so, mode, seed, budget = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
    res = run(so, mode, seed, budget)
    first = res["violations"][0] if res["violations"] else None
    target = next((v for v in res["violations"] if v["kind"] == "stale_revival"), None)
    print(json.dumps({"artifact": so.split("/")[-1], "mode": mode, "seed": seed,
                      "clean": res["clean"], "first": first, "target": target,
                      "n_violations": len(res["violations"])}))
    if first:
        for step in res["trace"][-6:]:
            print("   ", step, file=sys.stderr)
