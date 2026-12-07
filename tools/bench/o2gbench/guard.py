# SPDX-License-Identifier: MIT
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

GPU1_IN_VM: while it exists, GPU1 is handed to a virtual machine. No run starts (as with GPU_STOP), and
`o2g-bench gpus` lists GPU0 alone: no NVML call names GPU1 and no sysfs file of it is read. Its place is
$O2G_GPU1_IN_VM_FILE, else next to GPU_STOP. GPU1_VM_ONLY next to it (GPU1 kept for a virtual machine for
good) counts the same. Only whoever runs the machine makes and removes them; the tools never do.
"""
import os
import subprocess
import threading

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
VM_NAME = "GPU1_IN_VM"
VM_ONLY_NAME = "GPU1_VM_ONLY"


def stop_file(guard=None):
    """Where the stop file would be ('' when there is no way to know)."""
    env = os.environ.get("O2G_GPU_STOP_FILE", "") or os.environ.get("O2G_GPU_STOP", "")
    if env:
        return env
    if guard:
        return os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(guard))), STOP_NAME)
    return ""


def vm_file(guard=None):
    """Where GPU1_IN_VM would be ('' when there is no way to know)."""
    env = os.environ.get("O2G_GPU1_IN_VM_FILE", "")
    if env:
        return env
    f = stop_file(guard)
    return os.path.join(os.path.dirname(f), VM_NAME) if f else ""


def vm_files(guard=None):
    """GPU1_IN_VM (vm_file) and GPU1_VM_ONLY next to it; [] when there is no way to know."""
    f = vm_file(guard)
    return [f, os.path.join(os.path.dirname(f), VM_ONLY_NAME)] if f else []


def vm_file_set(guard=None):
    """The first of vm_files() that exists, else ''."""
    return next((f for f in vm_files(guard) if os.path.exists(f)), "")


def gpu1_in_vm(guard=None):
    return bool(vm_file_set(guard))


def check_stop(guard=None):
    """Raise GuardError while the stop file or GPU1_IN_VM exists."""
    f = stop_file(guard)
    if f and os.path.exists(f):
        raise GuardError(f"{STOP_NAME} is set ({f}): no GPU run starts until it is removed")
    if gpu1_in_vm(guard):
        f = vm_file_set(guard)
        raise GuardError(f"{os.path.basename(f)} is set ({f}): GPU1 is handed to a virtual machine; "
                         "no GPU run starts and nothing touches GPU1 until it is removed")


def call(guard, phase, rundir, timeout=120):
    """Run `<guard> <phase> <rundir>`; returns (exit code, output). A guard that hangs counts as STOP."""
    os.makedirs(rundir, exist_ok=True)
    box = {}

    def _go():   # waited on from a daemon thread: a guard stuck in the driver cannot hang the runner
        try:
            p = subprocess.Popen([guard, phase, rundir], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 stdin=subprocess.DEVNULL, text=True, start_new_session=True)
            box["p"] = p
            box["out"] = p.communicate()[0].strip()
            box["rc"] = p.returncode
        except OSError as e:
            box["out"], box["rc"] = f"guard {phase} could not run: {e}", STOP
    t = threading.Thread(target=_go, daemon=True)
    t.start()
    t.join(timeout)
    if t.is_alive():
        try:
            os.killpg(box["p"].pid, 9)
        except (KeyError, OSError):
            pass
        out, rc = f"guard {phase} timed out after {timeout} s", STOP
    else:
        out, rc = box["out"], box["rc"]
    with open(os.path.join(rundir, f"guard.{phase}.out"), "w") as f:
        f.write(f"rc={rc}\n{out}\n")
    return rc, out
