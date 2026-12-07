# SPDX-License-Identifier: MIT
"""An in-memory process table that stands in for o2gapp.procs.LinuxProcesses in tests: nothing is started.

    fake = FakeProcesses()
    h = fake.spawn(argv, env, cwd, log)      # the run's leader; its own group and session
    fake.child(h.pid, "game.exe")            # a process below it
    fake.service(h.pid, "winedevice.exe")    # a Wine service that left the group (same session)
    fake.exit(h.pid, 0)                      # the leader ends; h.wait() returns 0

A process with ignores_term=True survives end_group and soft signals (like gamescope's reaper); hard
signals always end it. fake.log lists every call, so tests can check the order of what the Runner did.
"""
import itertools
import threading


class _Proc:
    def __init__(self, pid, start, ppid, pgid, sid, name, ignores_term):
        self.pid, self.start, self.ppid, self.pgid, self.sid = pid, start, ppid, pgid, sid
        self.name, self.ignores_term = name, ignores_term
        self.code = None
        self.done = threading.Event()


class FakeHandle:
    def __init__(self, fake, pid):
        self.fake, self.pid = fake, pid

    def wait(self, timeout=None):
        p = self.fake.table[self.pid]
        p.done.wait(timeout)
        return p.code


class FakeProcesses:
    name = "fake"
    supported = True
    why_not = ""

    def __init__(self, fail_spawn=None):
        self.table = {}
        self.log = []
        self.fail_spawn = fail_spawn
        self._pid = itertools.count(4000)
        self._tick = itertools.count(1000)
        self._lock = threading.Lock()
        self.spawned = []

    # ---------- building the table ----------
    def _new(self, ppid, pgid, sid, name, ignores_term):
        with self._lock:
            pid = next(self._pid)
            p = _Proc(pid, next(self._tick), ppid, pgid if pgid else pid, sid if sid else pid, name, ignores_term)
            self.table[pid] = p
            return p

    def child(self, parent, name, ignores_term=False):
        par = self.table[parent]
        return self._new(parent, par.pgid, par.sid, name, ignores_term).pid

    def service(self, leader, name, ignores_term=False):
        """Same session, its own group (setsid-like double fork): only the session scan finds it."""
        par = self.table[leader]
        p = self._new(1, 0, par.sid, name, ignores_term)
        p.pgid = p.pid
        return p.pid

    def exit(self, pid, code=0):
        p = self.table[pid]
        if p.code is None:
            p.code = code
            p.done.set()

    def running(self, pid):
        p = self.table.get(pid)
        return p is not None and p.code is None

    def reuse(self, pid):
        """The pid now belongs to another process (new start time)."""
        p = self.table[pid]
        p.start = next(self._tick)

    # ---------- the backend interface ----------
    def spawn(self, argv, env, cwd, log_path):
        self.log.append(("spawn", list(argv)))
        if self.fail_spawn:
            raise OSError(self.fail_spawn)
        p = self._new(0, 0, 0, "sh", False)
        self.spawned.append((list(argv), dict(env), str(cwd), str(log_path)))
        return FakeHandle(self, p.pid)

    def script_argv(self, path):
        return ["sh", str(path)]

    def start_time(self, pid):
        p = self.table.get(pid)
        return p.start if p is not None and p.code is None else None

    def descendants(self, pid):
        out, todo = [], [pid]
        while todo:
            cur = todo.pop()
            for p in list(self.table.values()):
                if p.ppid == cur and p.code is None:
                    out.append((p.pid, p.start))
                    todo.append(p.pid)
        return out

    def session_procs(self, sid, since, names):
        return [(p.pid, p.start) for p in list(self.table.values())
                if p.code is None and p.sid == sid and p.start >= since and names(p.name)]

    def end_group(self, pid):
        self.log.append(("end_group", pid))
        for p in list(self.table.values()):
            if p.pgid == pid and p.code is None and not p.ignores_term:
                self.exit(p.pid, -15)

    def signal_exact(self, procs, hard=False):
        procs = list(procs)
        self.log.append(("signal", sorted(pid for pid, _ in procs), hard))
        for pid, st in procs:
            p = self.table.get(pid)
            if p is None or p.code is not None or p.start != st:
                continue                                   # gone, or a reused pid: never touched
            if hard:
                self.exit(pid, -9)
            elif not p.ignores_term:
                self.exit(pid, -15)

    def run_quiet(self, argv, env, timeout):
        self.log.append(("run", list(argv), env.get("WINEPREFIX")))
        return 0
