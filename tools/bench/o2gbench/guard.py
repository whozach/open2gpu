"""Optional GPU guard around every GPU run.

A guard is an executable with the interface `<guard> pre <dir>` / `<guard> post <dir>`:
  pre:  exit 0 = healthy, start; anything else = do not start.
  post: exit 0 = ok; 2 = minor (logged, continue); 3 or more = stop the whole series.
It typically records kernel-log and PCIe error state around the run and keeps its files in <dir>.

Runners take the guard from --guard PATH or $O2G_GPU_GUARD. A GPU run without a guard needs an
explicit --no-guard, so a forgotten setting cannot silently skip it.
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
