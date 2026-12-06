"""Optional GPU guard around every GPU run.

A guard is an executable with the interface `<guard> pre <dir>` / `<guard> post <dir>`:
  pre:  exit 0 = healthy, start; anything else = do not start.
  post: exit 0 = ok; 2 = minor (logged, continue); 3 or more = stop the whole series.
It typically records kernel-log and PCIe error state around the run and keeps its files in <dir>.

Runners take the guard from --guard PATH or $O2G_GPU_GUARD. A GPU run without a guard needs an
explicit --no-guard, so a forgotten setting cannot silently skip it.

Stop file: while a file named GPU_STOP exists, no GPU run starts, with or without a guard. Its place
is $O2G_GPU_STOP_FILE, else `GPU_STOP` in the folder above the guard's own folder
(<testing>/tools/<guard> -> <testing>/GPU_STOP). Only the person who made it removes it.
"""
import os
import subprocess

STOP = 3


class GuardError(SystemExit):
    pass


def resolve(path=None, disabled=False):
    """Guard path to use, or None when explicitly disabled. Raises GuardError when neither is given."""
    if disabled:
        return None
    path = path or os.environ.get("O2G_GPU_GUARD", "")
    if not path:
        raise GuardError("no GPU guard: pass --guard PATH or set O2G_GPU_GUARD (or --no-guard to run without one)")
    if path == "none":
        return None
    if not (os.path.isfile(path) and os.access(path, os.X_OK)):
        raise GuardError(f"GPU guard not found or not executable: {path}")
    return path


STOP_NAME = "GPU_STOP"


def stop_file(guard=None):
    """Where the stop file would be ('' when there is no way to know)."""
    env = os.environ.get("O2G_GPU_STOP_FILE", "")
    if env:
        return env
    if guard:
        return os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(guard))), STOP_NAME)
    return ""


def check_stop(guard=None):
    """Raise GuardError while the stop file exists."""
    f = stop_file(guard)
    if f and os.path.exists(f):
        raise GuardError(f"{STOP_NAME} is set ({f}): no GPU run starts until it is removed")


def call(guard, phase, rundir, timeout=120):
    """Run `<guard> <phase> <rundir>`; returns (exit code, output). A guard that hangs counts as STOP."""
    os.makedirs(rundir, exist_ok=True)
    try:
        p = subprocess.run([guard, phase, rundir], capture_output=True, text=True, timeout=timeout,
                           stdin=subprocess.DEVNULL)
        out, rc = (p.stdout + p.stderr).strip(), p.returncode
    except subprocess.TimeoutExpired:
        out, rc = f"guard {phase} timed out after {timeout} s", STOP
    except OSError as e:
        out, rc = f"guard {phase} could not run: {e}", STOP
    with open(os.path.join(rundir, f"guard.{phase}.out"), "w") as f:
        f.write(f"rc={rc}\n{out}\n")
    return rc, out
