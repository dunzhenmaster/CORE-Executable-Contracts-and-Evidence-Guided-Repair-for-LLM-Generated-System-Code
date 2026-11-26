#!/usr/bin/env python3
"""Experiment A missing cell: an ordinary model-based stateful tester for T4.

Drives a real cooperative-kernel artifact through ctypes. Each thread program is
a Python generator; one kernel call is performed per invocation (one k_run(1)
step), and a hand-written model of the contract (FIFO lock queue with direct
handoff and no barging, condition-variable wait/signal/broadcast, join wakeup) is
checked after every step.

This is an independent instrument, not the hidden suite: it is a randomized
scenario generator over the contract's obligations.

Usage:
  python3 t4_stateful.py <artifact.so> [seeds]      # e.g. 200
  python3 t4_stateful.py <artifact.so> --one 7
Output: one JSON line per seed, then a summary line.
"""
from __future__ import annotations

import ctypes
import json
import random
import sys

K_TID_NONE = -1
K_UNUSED, K_READY, K_BLOCKED, K_EXITED = 0, 1, 2, 3
K_EPERM = 3
K_PENDING = 1


class Kernel:
    def __init__(self, path):
        L = ctypes.CDLL(path)
        self.lib = L
        L.k_init.restype = None
        L.k_spawn.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        L.k_spawn.restype = ctypes.c_int
        L.k_run.argtypes = [ctypes.c_int]
        L.k_run.restype = ctypes.c_int
        L.k_state.argtypes = [ctypes.c_int]
        L.k_state.restype = ctypes.c_int
        L.k_current.restype = ctypes.c_int
        L.k_yield.restype = None
        L.k_exit.restype = None
        L.k_join.argtypes = [ctypes.c_int]
        L.k_join.restype = ctypes.c_int
        L.k_lock_create.restype = ctypes.c_int
        L.k_cond_create.restype = ctypes.c_int
        L.k_lock_acquire.argtypes = [ctypes.c_int]
        L.k_lock_acquire.restype = ctypes.c_int
        L.k_lock_release.argtypes = [ctypes.c_int]
        L.k_lock_release.restype = ctypes.c_int
        L.k_lock_owner.argtypes = [ctypes.c_int]
        L.k_lock_owner.restype = ctypes.c_int
        L.k_cond_wait.argtypes = [ctypes.c_int, ctypes.c_int]
        L.k_cond_wait.restype = ctypes.c_int
        L.k_cond_signal.argtypes = [ctypes.c_int]
        L.k_cond_signal.restype = ctypes.c_int
        L.k_cond_broadcast.argtypes = [ctypes.c_int]
        L.k_cond_broadcast.restype = ctypes.c_int

    def __getattr__(self, name):
        return getattr(self.lib, name)


class Thread:
    def __init__(self, tid, gen):
        self.tid = tid
        self.gen = gen
        self.pending = None
        self.started = False
        self.deliver = None
        self.has_deliver = False
        self.done = False
        self.cb = None


class Env:
    def __init__(self, k):
        self.k = k
        self.viol = []
        self.held = {}
        self.lockq = {}
        self.condq = {}
        self.expected = {}
        self.wake_events = {}
        self.registered = {}
        self.wake_order = []
        self.waiters_done = set()
        self.steps = 0

    def fail(self, msg):
        self.viol.append(msg)

    def new_lock(self):
        l = self.k.k_lock_create()
        if l < 0:
            self.fail("k_lock_create failed")
        self.lockq[l] = []
        self.expected[l] = None
        return l

    def new_cond(self):
        c = self.k.k_cond_create()
        if c < 0:
            self.fail("k_cond_create failed")
        self.condq[c] = []
        self.wake_events[c] = 0
        return c

    # ---- single-call wrappers (model updates happen exactly once) -----
    def op_acquire(self, tid, lock):
        r = self.k.k_lock_acquire(lock)
        if r == K_PENDING:
            if tid not in self.lockq[lock]:
                self.lockq[lock].append(tid)
        elif r == 0:
            if tid in self.lockq[lock]:
                self.lockq[lock].remove(tid)
            self.held[tid] = lock
        return r

    def op_wait(self, tid, cond, lock):
        r = self.k.k_cond_wait(cond, lock)
        if r == K_PENDING:
            self.held.pop(tid, None)
            if not any(t == tid for t, _ in self.condq[cond]):
                self.condq[cond].append((tid, lock))
                self.registered[tid] = self.wake_events[cond]
            q = self.lockq[lock]
            self.expected[lock] = q[0] if q else K_TID_NONE
        elif r == 0:
            if self.registered.get(tid, 0) >= self.wake_events[cond]:
                self.fail(f"t{tid} woke without a signal after it started waiting")
            if self.k.k_lock_owner(lock) != tid:
                self.fail(f"t{tid} returned from k_cond_wait without owning the lock")
            if tid in self.lockq[lock]:
                self.lockq[lock].remove(tid)
            self.held[tid] = lock
            self.wake_order.append(tid)
            self.waiters_done.add(tid)
        return r

    def op_release(self, tid, lock):
        r = self.k.k_lock_release(lock)
        if r == 0:
            self.held.pop(tid, None)
            q = self.lockq[lock]
            self.expected[lock] = q[0] if q else K_TID_NONE
        return r

    def op_signal(self, cond, broadcast):
        r = self.k.k_cond_broadcast(cond) if broadcast else self.k.k_cond_signal(cond)
        if r == 0:
            waiters = self.condq[cond]
            if waiters:
                self.wake_events[cond] += 1
                moved = list(waiters) if broadcast else [waiters[0]]
                for item in moved:
                    waiters.remove(item)
                lock = moved[0][1]
                self.lockq[lock][0:0] = [t for t, _ in moved]
                if self.k.k_lock_owner(lock) == K_TID_NONE:
                    self.expected[lock] = moved[0][0]
        return r

    def check(self):
        for lock in self.lockq:
            owner = self.k.k_lock_owner(lock)
            holders = [t for t, l in self.held.items() if l == lock]
            if len(holders) > 1:
                self.fail(f"lock {lock}: {len(holders)} threads believe they hold it")
            for t in holders:
                if owner != t:
                    self.fail(f"lock {lock}: owner {owner}, but t{t} believes it holds it")
            exp = self.expected.get(lock)
            if exp is not None:
                self.expected[lock] = None
                if owner != exp:
                    self.fail(f"lock {lock}: handoff owner {owner}, contract requires {exp}")


def run_scenario(so_path, seed, max_steps=400):
    k = Kernel(so_path)
    env = Env(k)
    rng = random.Random(seed)
    threads = {}
    cbs = []

    def callback(arg):
        tid = k.k_current()
        th = threads.get(tid)
        if th is None or th.done:
            return
        try:
            if th.pending is not None:
                r = th.pending()
                if r == K_PENDING:
                    return
                th.pending = None
                th.deliver = r
                th.has_deliver = True
                return
            if th.has_deliver:
                action = th.gen.send(th.deliver)
                th.has_deliver = False
            else:
                action = th.gen.send(None)
            th.started = True
            r = action()
            if r == K_PENDING:
                th.pending = action
            else:
                th.deliver = r
                th.has_deliver = True
        except StopIteration:
            th.done = True
        except Exception as exc:
            env.fail(f"tester exception: {exc!r}")
            try:
                k.k_exit()
            except Exception:
                pass

    CB = ctypes.CFUNCTYPE(None, ctypes.c_void_p)

    def spawn(factory, role):
        cb = CB(callback)
        cbs.append(cb)
        tid = k.k_spawn(cb, None)
        if tid < 0:
            env.fail("k_spawn failed")
            return None
        th = Thread(tid, factory(tid))
        th.cb = cb
        th.role = role
        threads[tid] = th
        return tid

    def steps(n):
        for _ in range(n):
            if k.k_run(1) == 0:
                return False
            env.steps += 1
            env.check()
        return True

    # ---- programs: one kernel action per invocation -------------------
    def waiter_prog(tid, lock, cond):
        r = yield lambda: env.op_acquire(tid, lock)
        if r != 0:
            env.fail(f"waiter t{tid}: acquire {r}")
            k.k_exit(); return
        r = yield lambda: env.op_wait(tid, cond, lock)
        if r != 0:
            env.fail(f"waiter t{tid}: cond_wait {r}")
            k.k_exit(); return
        r = yield lambda: env.op_release(tid, lock)
        if r != 0:
            env.fail(f"waiter t{tid}: release {r}")
        k.k_exit()

    def signaller_prog(tid, lock, cond, mode, holds):
        r = yield lambda: env.op_acquire(tid, lock)
        if r != 0:
            env.fail(f"signaller t{tid}: acquire {r}")
            k.k_exit(); return
        for _ in range(holds):
            yield lambda: (k.k_yield(), 0)[1]
        r = yield (lambda: env.op_signal(cond, True)) if mode == "broadcast" \
            else (lambda: env.op_signal(cond, False))
        if r != 0:
            env.fail(f"signaller t{tid}: signal {r}")
        r = yield lambda: env.op_release(tid, lock)
        if r != 0:
            env.fail(f"signaller t{tid}: release {r}")
        k.k_exit()

    def nuisance_prog(tid, lock):
        r = yield lambda: env.op_acquire(tid, lock)
        if r != 0:
            env.fail(f"nuisance t{tid}: acquire {r}")
            k.k_exit(); return
        r = yield lambda: env.op_release(tid, lock)
        if r != 0:
            env.fail(f"nuisance t{tid}: release {r}")
        k.k_exit()

    def nonowner_prog(tid, lock):
        r = yield lambda: k.k_lock_release(lock)
        if r != -K_EPERM:
            env.fail(f"t{tid} released a lock it does not own: {r}")
        k.k_exit()

    def late_waiter_prog(tid, lock, cond):
        r = yield lambda: env.op_acquire(tid, lock)
        if r != 0:
            env.fail(f"late waiter t{tid}: acquire {r}")
            k.k_exit(); return
        r = yield lambda: env.op_wait(tid, cond, lock)
        if r == 0:
            env.fail("a signal sent with no waiter was remembered")
        k.k_exit()

    def join_prog(tid, target):
        r = yield lambda: k.k_join(target)
        if r != 0:
            env.fail(f"joiner t{tid}: join {r}")
        k.k_exit()

    def target_prog(tid, spins):
        for _ in range(spins):
            yield lambda: (k.k_yield(), 0)[1]
        k.k_exit()

    k.k_init()
    lock = env.new_lock()
    cond = env.new_cond()
    if env.viol:
        return env

    # 1. two waiters, each run until blocked
    w1 = spawn(lambda tid: waiter_prog(tid, lock, cond), "waiter")
    steps(10)
    w2 = spawn(lambda tid: waiter_prog(tid, lock, cond), "waiter")
    steps(10)
    for w in (w1, w2):
        if w is not None and k.k_state(w) != K_BLOCKED:
            env.fail(f"waiter t{w} did not block")

    # 2. signaller acquires and holds through a few steps
    n_nuis = rng.randint(1, 3)
    mode = "broadcast" if rng.random() < 0.4 else "signal"
    s = spawn(lambda tid: signaller_prog(tid, lock, cond, mode, n_nuis + rng.randint(2, 3)),
              "signaller")
    steps(1)

    # 3. nuisances queue while the signaller holds; one non-owner tries to release
    for _ in range(n_nuis):
        spawn(lambda tid: nuisance_prog(tid, lock), "nuisance")
        steps(1)
    spawn(lambda tid: nonowner_prog(tid, lock), "nonowner")
    steps(2)

    # 4. let the signaller finish; waiters and nuisances proceed
    steps(80)
    if mode == "signal" and not env.waiters_done:
        env.fail("signal did not wake any waiter")
    if mode == "broadcast":
        for w in (w1, w2):
            if w is not None and w not in env.waiters_done:
                env.fail(f"broadcast did not wake waiter t{w}")

    # 5. a signal with no waiter must not be remembered
    if k.k_cond_signal(cond) != 0:
        env.fail("signal with no waiter returned nonzero")
    late = spawn(lambda tid: late_waiter_prog(tid, lock, cond), "late")
    steps(30)
    if late is not None and k.k_state(late) not in (K_BLOCKED, K_EXITED):
        env.fail("late waiter did not block")

    # 6. join wakeup
    k.k_init()
    lock = env.new_lock()
    cond = env.new_cond()
    threads.clear()
    env.lockq = {lock: []}
    env.condq = {cond: []}
    env.held.clear()
    env.expected = {lock: None}
    tgt = spawn(lambda tid: target_prog(tid, rng.randint(1, 3)), "target")
    j = spawn(lambda tid: join_prog(tid, tgt), "joiner")
    steps(30)
    if j is not None and k.k_state(j) != K_EXITED:
        env.fail("joiner was not woken when the target exited")
    return env


def main():
    so = sys.argv[1]
    if sys.argv[2] == "--one":
        seeds = [int(sys.argv[3])]
    else:
        seeds = list(range(1, int(sys.argv[2]) + 1))
    bad = 0
    for seed in seeds:
        env = run_scenario(so, seed)
        print(json.dumps({"seed": seed, "violations": env.viol, "steps": env.steps}))
        if env.viol:
            bad += 1
    print(json.dumps({"summary": {"seeds": len(seeds), "failing_seeds": bad}}))


if __name__ == "__main__":
    main()
