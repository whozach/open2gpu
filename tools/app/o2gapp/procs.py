"""Starting and ending the processes of a run, behind one interface.

The launcher and Runner (launcher.py) only talk to a `Processes` backend:

    spawn(argv, env, cwd, log_path) -> handle   start a run in its own group/session; handle.pid, handle.wait()
    script_argv(path)                            how to run a generated run script (["sh", path] on Linux)
    start_time(pid)                              identity of a live process (None = gone); guards against pid reuse
    descendants(pid)                             [(pid, start)] of every process below pid
    session_procs(sid, since, names)             [(pid, start)] in session sid, started at/after `since`,
                                                 whose name matches `names(name)` (Wine services that left the group)
    end_group(pid)                               ask the run's whole group to end (SIGTERM on Linux)
    signal_exact(procs, hard)                    end exactly these (pid, start) pairs; hard = cannot be ignored
    run_quiet(argv, env, timeout)                run a helper to the end, no output (wineserver -k); never raises

Backends:
  - LinuxProcesses: `sh`, a new session per run (start_new_session), killpg, and /proc/<pid>/stat only (never
    cmdline or environ: those reads can hang when a process is stuck in the GPU driver).
  - UnsupportedProcesses: Windows, until its own backend exists (Job Objects; docs/app-windows.md). Every start
    is refused with a plain reason; nothing is guessed.
  - test/fakeprocs.py: an in-memory process table for tests (no process is started).
"""
import os
import signal
import subprocess

from . import paths

NOT_ON_WINDOWS = ("Starting games on Windows is not available yet: the app's Windows process backend "
                  "is not written (see docs/app-windows.md).")


class Processes:
    name = "base"
    supported = True
    why_not = ""

    def spawn(self, argv, env, cwd, log_path):
        raise NotImplementedError

    def script_argv(self, path):
        raise NotImplementedError

    def start_time(self, pid):
        raise NotImplementedError

    def descendants(self, pid):
        raise NotImplementedError

    def session_procs(self, sid, since, names):
        raise NotImplementedError

    def end_group(self, pid):
        raise NotImplementedError

    def signal_exact(self, procs, hard=False):
        raise NotImplementedError

    def run_quiet(self, argv, env, timeout):
        raise NotImplementedError


class LinuxProcesses(Processes):
    name = "linux"

    def spawn(self, argv, env, cwd, log_path):
        with open(log_path, "ab", buffering=0) as log:
            return subprocess.Popen(argv, env=env, cwd=str(cwd), stdin=subprocess.DEVNULL,
                                    stdout=log, stderr=subprocess.STDOUT, start_new_session=True)

    def script_argv(self, path):
        return ["sh", str(path)]

    @staticmethod
    def _stat(pid):
        """(name, fields after the name) from /proc/<pid>/stat, or None."""
        try:
            with open(f"/proc/{pid}/stat") as f:
                raw = f.read()
            return raw[raw.index("(") + 1:raw.rindex(")")], raw.rsplit(")", 1)[1].split()
        except (OSError, ValueError, IndexError):
            return None

    def start_time(self, pid):
        s = self._stat(pid)
        try:
            return int(s[1][19]) if s else None
        except (ValueError, IndexError):
            return None

    def _all(self):
        for d in os.listdir("/proc"):
            if d.isdigit():
                s = self._stat(d)
                if s:
                    yield int(d), s[0], s[1]

    def descendants(self, pid):
        kids = {}
        for p, _, rest in self._all():
            try:
                kids.setdefault(int(rest[1]), []).append(p)
            except (ValueError, IndexError):
                continue
        out, todo = [], [pid]
        while todo:
            for c in kids.get(todo.pop(), []):
                st = self.start_time(c)
                if st is not None:
                    out.append((c, st))
                    todo.append(c)
        return out

    def session_procs(self, sid, since, names):
        out = []
        for p, comm, rest in self._all():
            try:
                session, st = int(rest[3]), int(rest[19])
            except (ValueError, IndexError):
                continue
            if session == sid and st >= since and names(comm):
                out.append((p, st))
        return out

    def end_group(self, pid):
        try:
            os.killpg(pid, signal.SIGTERM)
        except (ProcessLookupError, PermissionError):
            pass

    def signal_exact(self, procs, hard=False):
        sig = signal.SIGKILL if hard else signal.SIGTERM
        for pid, st in procs:
            if self.start_time(pid) == st:          # still the same process, not a reused pid
                try:
                    os.kill(pid, sig)
                except ProcessLookupError:
                    pass

    def run_quiet(self, argv, env, timeout):
        try:
            return subprocess.run(argv, env=env, timeout=timeout, stdin=subprocess.DEVNULL,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode
        except (OSError, subprocess.TimeoutExpired):
            return None


class UnsupportedProcesses(Processes):
    """No process control on this system yet: every start is refused, nothing is ever signalled."""
    name = "unsupported"
    supported = False

    def __init__(self, why=NOT_ON_WINDOWS):
        self.why_not = why

    def spawn(self, argv, env, cwd, log_path):
        raise OSError(self.why_not)

    def script_argv(self, path):
        return [str(path)]

    def start_time(self, pid):
        return None

    def descendants(self, pid):
        return []

    def session_procs(self, sid, since, names):
        return []

    def end_group(self, pid):
        pass

    def signal_exact(self, procs, hard=False):
        pass

    def run_quiet(self, argv, env, timeout):
        return None


_current = None


def current():
    """The backend for this system (set_current() replaces it, for tests)."""
    global _current
    if _current is None:
        _current = UnsupportedProcesses() if paths.is_windows() else LinuxProcesses()
    return _current


def set_current(backend):
    """Use `backend` from now on (None: pick again for this system). Returns the previous one."""
    global _current
    old, _current = _current, backend
    return old
