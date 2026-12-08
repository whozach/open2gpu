# SPDX-License-Identifier: MIT
"""Turn a profile into a run: a run folder with run.sh, env.txt, log.txt, run.json, then start/stop it.

Every run is a new process group started by the app. Nothing else is ever signalled, and nothing is
killed by name. The generated run.sh is the whole launch, so a run can be repeated by hand.
"""
import json
import math
import os
import re
import shlex
import shutil
import signal
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path

from . import fileio, paths, procs, profiles, safety, titles
from .strings import t

EXIT_TAG = "open2gpu: exit="
GUARD_TAG = "open2gpu: guard rc="
GUARD_PRE_TAG = "open2gpu: guard pre rc="
REFUSED_TAG = "open2gpu: refused: "
STOP_NAME = "GPU_STOP"       # while this file exists, no GPU run starts
VM_NAME = "GPU1_IN_VM"       # while this file exists, GPU1 belongs to a virtual machine: nothing touches it,
                             # no run starts (made and removed only by whoever runs the machine, never by the app)
VM_ONLY_NAME = "GPU1_VM_ONLY"  # the same, for a GPU1 kept for a virtual machine for good; next to GPU1_IN_VM
TOUCH_NAME = "GPU1_TOUCH_OK"  # the first light GPU1 check passed; holds "boot_id=<boot>" (written by the test scripts)
PAIR_TOOL = "tools/pair-refuse.sh"   # in the testing folder: the test scripts' two-GPU gates are in use there
BOOT_ID_FILE = "/proc/sys/kernel/random/boot_id"
REFUSED_EXIT = 97            # the guard refused to start the run
TEST_TIMEOUT_S = 300
TEST_GAP_S = 10              # idle time between GPU test runs
GUARD_TIMEOUT_S = 120        # a guard call that takes longer counts as failed (post: STOP)
GROUP_WAIT_S = 10            # before the post check: longest wait for the run's other processes to end
GROUP_LEFT_TAG = "open2gpu: processes of the run still there at the post check: "


@dataclass
class Plan:
    run_id: str
    run_dir: Path
    argv: list
    env: dict              # full environment of the run
    shown_env: dict        # the variables the app sets (for env.txt and the editor preview)
    script: str              # run.sh: guard pre, the wrapped game.sh, guard post
    frames_csv: str = ""
    prefix: str = ""
    wineserver: str = ""
    inner: str = ""          # game.sh: prefix, file copies, the program itself
    guard: str = ""
    errors: list = field(default_factory=list)


def wine_for(p, s):
    return (p.wine or s.wine or "").strip()


def prefix_for(p):
    if p.prefix.strip():
        return str(Path(p.prefix).expanduser())
    name = "test" if p.kind == "test" else p.id
    return str(paths.prefixes_dir() / name)


def clock_offset_ns():
    """CLOCK_MONOTONIC minus CLOCK_MONOTONIC_RAW, for the render build's frame times. Windows has neither
    clock (time.clock_gettime_ns does not exist there): "0"."""
    if not hasattr(time, "clock_gettime_ns") or not hasattr(time, "CLOCK_MONOTONIC_RAW"):
        return "0"
    return str(time.clock_gettime_ns(time.CLOCK_MONOTONIC) - time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW))


def preview_env(p, s, display_hz=0):
    """What the editor shows: the variables a launch would set, with run paths shortened."""
    try:
        pl = plan(p, s, check=False, display_hz=display_hz)
    except (ValueError, IndexError):
        return {}
    out = {}
    for k, v in pl.shown_env.items():
        out[k] = v.replace(str(pl.run_dir), "<run folder>")
    if p.hidden or p.kind == "test":
        out["(hidden)"] = "gamescope headless; DISPLAY and WAYLAND_DISPLAY removed"
    return out


RUN_FOLDER = "<run folder>"
RUN_FILES = ("run.sh", "game.sh", "env.txt", "argv.txt", "log.txt", "run.json")


def dry_run(p, s, display_hz=0, now=None):
    """Everything a launch would do, without doing any of it: nothing is written and nothing starts.

    Returns {ok, errors, argv, command, run_sh, game_sh, env: [{k, v}], removed, files}. The scripts
    are built even when the launch would be refused, so the user sees what it would have run."""
    out = {"ok": False, "errors": [], "argv": [], "command": "", "run_sh": "", "game_sh": "",
           "env": [], "removed": [], "files": list(RUN_FILES)}
    try:
        out["errors"] = list(plan(p, s, now=now, display_hz=display_hz).errors)
        pl = plan(p, s, now=now, check=False, display_hz=display_hz)
    except (ValueError, IndexError) as e:
        out["errors"] = out["errors"] or [t("launch.cannot_build", reason=e)]
        return out
    rd = str(pl.run_dir)

    def short(x):
        return x.replace(rd, RUN_FOLDER)
    out["ok"] = not out["errors"]
    out["argv"] = [short(a) for a in pl.argv]
    out["command"] = short(" ".join(shlex.quote(a) for a in pl.argv))   # quoted as run.sh quotes it
    out["run_sh"] = short(pl.script)
    out["game_sh"] = short(pl.inner)
    out["env"] = [{"k": k, "v": short(v)} for k, v in pl.shown_env.items()]
    out["removed"] = sorted(k for k in os.environ if k not in pl.env)
    return out


def dry_run_text(d):
    """Plain-text form of dry_run() for the CLI and the Copy button."""
    lines = ["# " + t("dry.title")]
    if d["errors"]:
        lines.append("# " + t("dry.refused"))
        lines += [f"#   {e}" for e in d["errors"]]
    if not d["command"]:
        return "\n".join(lines) + "\n"
    lines += ["", "## " + t("dry.command"), d["command"], "", "## " + t("dry.vars_set")]
    lines += [f"{r['k']}={r['v']}" for r in d["env"]] or [t("dry.none")]
    if d["removed"]:
        lines += ["", "## " + t("dry.vars_removed"), " ".join(d["removed"])]
    lines += ["", "## run.sh", d["run_sh"].rstrip("\n"), "", "## game.sh", d["game_sh"].rstrip("\n"),
              "", "## " + t("dry.files", folder=RUN_FOLDER), " ".join(d["files"])]
    return "\n".join(lines) + "\n"


def guard_for(s):
    """The GPU guard (`<guard> pre|post <dir>`) from Settings or $O2G_GPU_GUARD; '' = none."""
    g = (getattr(s, "gpu_guard", "") or os.environ.get("O2G_GPU_GUARD", "")).strip()
    return "" if g in ("", "none") else str(Path(g).expanduser())


def stop_file_for(guard):
    """$O2G_GPU_STOP_FILE, else GPU_STOP in the folder above the guard's folder; '' = unknown."""
    env = os.environ.get("O2G_GPU_STOP_FILE", "").strip()
    if env:
        return env
    return str(Path(guard).resolve().parent.parent / STOP_NAME) if guard else ""


def vm_file_for(guard):
    """$O2G_GPU1_IN_VM_FILE, else GPU1_IN_VM next to GPU_STOP (the folder above the guard's folder); '' = unknown."""
    env = os.environ.get("O2G_GPU1_IN_VM_FILE", "").strip()
    if env:
        return env
    stop = stop_file_for(guard)
    return str(Path(stop).parent / VM_NAME) if stop else ""


def vm_files_for(guard):
    """Every file that hands GPU1 to a virtual machine: GPU1_IN_VM (vm_file_for) and GPU1_VM_ONLY next to it."""
    f = vm_file_for(guard)
    return [f, str(Path(f).parent / VM_ONLY_NAME)] if f else []


def vm_file_set(guard):
    """The first of vm_files_for() that exists, else vm_file_for() (where GPU1_IN_VM would be; '' = unknown).
    The app's GPU1-in-a-VM state is "this path exists"."""
    files = vm_files_for(guard)
    return next((f for f in files if fileio.marker_set(f)), files[0] if files else "")


def gpu1_in_vm(guard):
    """The path of the GPU1_IN_VM or GPU1_VM_ONLY file while one exists, else ''."""
    f = vm_file_set(guard)
    return f if fileio.marker_set(f) else ""


def touch_state(guard):
    """The first GPU1 check (GPU1_TOUCH_OK next to GPU_STOP), asked only where the test scripts' two-GPU gates are
    in use (their tools/pair-refuse.sh in the same folder; elsewhere nothing changes).
    {active, path, state: off | ok | missing | other_boot | no_boot_id}. ok only for a line "boot_id=<this boot>":
    a file of an earlier boot does not count, and an unreadable boot id counts as not passed (fail closed)."""
    stop = stop_file_for(guard)
    folder = Path(stop).parent if stop else None
    if folder is None or not (folder / PAIR_TOOL).exists():
        return {"active": False, "path": "", "state": "off"}
    path = str(folder / TOUCH_NAME)
    try:
        cur = fileio.read_head(os.environ.get("O2G_BOOT_ID_FILE") or BOOT_ID_FILE, 256).decode("utf-8").strip()
    except (OSError, UnicodeDecodeError, ValueError):
        cur = ""
    if not cur:
        return {"active": True, "path": path, "state": "no_boot_id"}
    try:
        lines = fileio.read_head(path, 64 << 10).decode("utf-8", "replace").splitlines()
    except (OSError, ValueError):
        return {"active": True, "path": path, "state": "missing"}
    return {"active": True, "path": path, "state": "ok" if f"boot_id={cur}" in lines else "other_boot"}


def touch_why(state):
    """Why the first GPU1 check does not count (touch_state()['state']), in words."""
    return {"missing": t("touch.missing"), "other_boot": t("touch.other_boot"),
            "no_boot_id": t("touch.no_boot_id")}.get(state, state)


def gap_problem(kind, now=None):
    """A test run must not start while another run is active or within TEST_GAP_S of the last one."""
    if kind != "test":
        return ""
    now = now or time.time()
    for r in list_runs(limit=5):
        if r.get("state") == "running":
            return t("launch.busy", name=r.get("profile_name"))
        if r.get("ended") and now - r["ended"] < TEST_GAP_S:
            return t("launch.gap", seconds=int(TEST_GAP_S - (now - r["ended"])) + 1, gap=TEST_GAP_S)
    return ""


def plan(p, s, now=None, check=True, display_hz=0):
    """Build the run without starting it. plan.errors non-empty = refused."""
    wine = str(Path(wine_for(p, s)).expanduser()) if wine_for(p, s) else ""
    guard = guard_for(s)
    errs = (profiles.validate(p) + safety.check(p, s, wine)) if check else []
    if check and guard and not os.access(guard, os.X_OK):
        errs.append(t("launch.guard_missing", path=guard))
    stopf = stop_file_for(guard)
    if check and fileio.marker_set(stopf):
        errs.append(t("launch.stop_set", path=stopf))
    vmf = vm_file_set(guard)
    if check and fileio.marker_set(vmf):
        errs.append(t("launch.gpu1_in_vm", path=vmf))
    if check and p.enabled and profiles.one_gpu(s):
        errs.append(t("launch.one_gpu"))
    elif check and p.enabled:                   # two-GPU rendering: where the test scripts' gates are in use, the
        tc = touch_state(guard)                 # first GPU1 check of this boot must have passed
        if tc["active"] and tc["state"] != "ok":
            errs.append(t("launch.gpu1_touch", path=tc["path"], why=touch_why(tc["state"])))
    if check and not procs.current().supported:
        errs.append(procs.current().why_not)
    if check and gap_problem(p.kind, now):
        errs.append(gap_problem(p.kind, now))
    stamp = time.strftime("%Y%m%d-%H%M%S", time.localtime(now))
    run_id = f"{stamp}-{p.id or profiles.slug(p.name)}"
    run_dir = paths.runs_dir() / run_id
    if errs:
        return Plan(run_id, run_dir, [], {}, {}, "", errors=errs)

    hidden = p.hidden or p.kind == "test"
    use_dlls = p.kind == "test" or (p.kind == "wine" and p.enabled)
    frames_csv = str(run_dir / "frames.csv") if (use_dlls or (p.kind == "native" and p.enabled)) else ""

    shown = {}
    shown.update(profiles.render_env(p, s, frames_csv or None, display_hz=display_hz))
    if p.kind == "test" and not p.enabled:
        shown["O2G_FRAMES_CSV"] = frames_csv     # the fork logs frames even with AFR off
    if p.kind != "test":
        shown.update(titles.env_for(p))          # only the path of the app's title profiles; the build reads it
    lines = ["#!/bin/sh", f"# Open2GPU: the program part of profile '{p.name}' ({p.kind}); run.sh starts it.", "set -u",
             # Stop sends SIGTERM to the whole group. This shell outlives it and waits for its program, so run.sh
             # (and the guard's post check) go on only once the program is gone, after a SIGKILL if it ignores
             # SIGTERM. A handler, not '' (ignore): an ignored signal would stay ignored in the program.
             "trap ':' TERM INT HUP"]
    prefix = wineserver = ""
    q = shlex.quote
    extra = shlex.split(p.args)

    if p.kind in ("wine", "test"):
        prefix = prefix_for(p)
        wineserver = str(Path(wine).parent / "wineserver")
        shown["WINEPREFIX"] = prefix
        shown["WINEDEBUG"] = "-all"
        shown["WINEDLLOVERRIDES"] = f"d3d11,dxgi={'n' if use_dlls else 'b'};mscoree=d;mshtml=d;winemenubuilder.exe=d"
        if use_dlls:
            shown["DXVK_LOG_PATH"] = str(run_dir)
            shown["DXVK_LOG_LEVEL"] = "info"
        if frames_csv:
            shown["O2G_CLOCK_OFFSET_NS"] = clock_offset_ns()
        lines.append(f'if [ ! -f {q(prefix + "/system.reg")} ]; then echo "open2gpu: making Wine prefix"; '
                     f'mkdir -p {q(prefix)} && {q(wine)} wineboot -i; {q(wineserver)} -w; fi')
        dlls = Path(s.dxvk_dlls).expanduser()
        if p.kind == "test":
            cwd = str(run_dir)
            lines.append(f"cp {q(str(Path(s.smoke_exe).expanduser()))} ./d3d11smoke.exe")
            lines.append(f"cp {q(str(dlls / 'd3d11.dll'))} {q(str(dlls / 'dxgi.dll'))} .")
            vkd3d = Path(wine).parent.parent / "lib/vkd3d/x86_64-windows"
            lines.append(f"[ -d {q(str(vkd3d))} ] && cp {q(str(vkd3d))}/libvkd3d*.dll . 2>/dev/null")
            w, h = p.hidden_size.split("x")
            cmd = [wine, "./d3d11smoke.exe", "--swapchain", "--size", p.hidden_size,
                   "--frames", str(p.test_frames)] + extra
            cap = f"dxvk.maxFrameRate = {p.test_fps}"      # keeps the test light on both GPUs
            shown["DXVK_CONFIG"] = f"{shown['DXVK_CONFIG']}; {cap}" if "DXVK_CONFIG" in shown else cap
        else:
            exe = Path(p.exe).expanduser()
            cwd = str(Path(p.workdir).expanduser()) if p.workdir else str(exe.parent)
            if use_dlls:
                sys32 = Path(prefix) / "drive_c/windows/system32"
                lines.append(f"cp {q(str(dlls / 'd3d11.dll'))} {q(str(dlls / 'dxgi.dll'))} {q(str(sys32))}/")
            cmd = [wine, str(exe)] + extra
    else:
        cwd = str(Path(p.workdir).expanduser()) if p.workdir else str(Path.home())
        cmd = shlex.split(p.command) + extra

    lines.append(f"cd {q(cwd)} || exit 1")
    lines.append(" ".join(q(c) for c in cmd))
    lines.append("rc=$?")
    lines.append(f'echo "{EXIT_TAG}$rc"')
    if wineserver:
        lines.append(f"{q(wineserver)} -k 2>/dev/null")
    lines.append("exit $rc")
    inner = "\n".join(lines) + "\n"

    env = dict(os.environ)
    for k in list(env):
        if k.startswith("O2G_") or k in ("DXVK_CONFIG", "DXVK_CONFIG_FILE", "WINEDLLOVERRIDES", "WINEPREFIX",
                                         "QT_QUICK_BACKEND", "QT_QPA_PLATFORM"):
            env.pop(k)
    env.update(shown)
    wrapped = ["sh", str(run_dir / "game.sh")]
    if hidden:
        for k in ("DISPLAY", "WAYLAND_DISPLAY"):
            env.pop(k, None)
        w, h = p.hidden_size.split("x")
        wrapped = [s.gamescope or "gamescope", "--backend", "headless", "-W", w, "-H", h, "--"] + wrapped
    if p.kind == "test":
        wrapped = ["timeout", "-k", "5", str(TEST_TIMEOUT_S), "nice", "-n", "10"] + wrapped
    out = ["#!/bin/sh", f"# Open2GPU run of profile '{p.name}' ({p.kind}). Generated; safe to re-run by hand.",
           "set -u", f"cd {q(str(run_dir))} || exit 1"]
    for f, name in [(stopf, STOP_NAME)] + [(v, Path(v).name) for v in vm_files_for(guard)]:   # any may appear after planning
        if f:
            out += [f"if [ -e {q(f)} ] || [ -L {q(f)} ]; then echo {q(REFUSED_TAG + t('launch.stop_refused', name=name))}; "
                    f'echo "{EXIT_TAG}{REFUSED_EXIT}"; exit {REFUSED_EXIT}; fi']
    if guard:
        out += [f"# GPU guard around the run: pre must pass; post rc >= 3 means stop all GPU work",
                # Stop (SIGTERM to the group) must not skip the post check: the shell waits for the
                # program to end, then still runs the guard.
                "trap 'echo \"open2gpu: stop requested\"' TERM INT HUP",
                f"timeout -k 5 {GUARD_TIMEOUT_S} {q(guard)} pre {q(str(run_dir))}; g=$?",
                f'echo "{GUARD_PRE_TAG}$g"',
                f'if [ $g -ne 0 ]; then echo {q(REFUSED_TAG + t("launch.guard_refused"))}; '
                f'echo "{EXIT_TAG}{REFUSED_EXIT}"; exit {REFUSED_EXIT}; fi']
    out += [" ".join(q(c) for c in wrapped), "rc=$?"]
    if guard:
        out += _group_wait_lines()
        out += [f"timeout -k 5 {GUARD_TIMEOUT_S} {q(guard)} post {q(str(run_dir))}; g=$?",
                f'echo "{GUARD_TAG}$g"',
                f'[ $g -ge 3 ] && echo "open2gpu: GPU guard says STOP all GPU work and report (rc $g)"']
    out += ["exit $rc"]
    script = "\n".join(out) + "\n"
    return Plan(run_id, run_dir, procs.current().script_argv(run_dir / "run.sh"), env, shown, script, frames_csv, prefix,
                wineserver, inner=inner, guard=guard)


def _group_wait_lines():
    """run.sh lines before the guard's post check: wait (at most GROUP_WAIT_S) until no other live process of the
    run's process group is left. run.sh starts its own session, so the group id is its own pid. When the program
    ends (or is stopped), its children may still be ending, and the post check must not run while they could still
    hold a GPU. Reads only /proc/<pid>/stat (state and group); zombies count as gone. No command substitution, so
    the loop never counts a subshell of its own. Skipped where /proc does not exist."""
    steps = GROUP_WAIT_S * 5
    return ["# wait (bounded) until the program's other processes are gone, then run the post check",
            f'w=0; left=0; while [ -r /proc/$$/stat ] && [ $w -lt {steps} ]; do left=0; '
            'for f in /proc/[0-9]*/stat; do [ "$f" = "/proc/$$/stat" ] && continue; '
            'l=""; read -r l 2>/dev/null < "$f" || [ -n "$l" ] || continue; '
            'set -- ${l##*) }; [ "${3-}" = "$$" ] && [ "${1-}" != Z ] && left=$((left + 1)); done; '
            '[ $left -eq 0 ] && break; sleep 0.2; w=$((w + 1)); done',
            f'[ $left -gt 0 ] && echo "{GROUP_LEFT_TAG}$left"']


# ---------- run records ----------

def _proc_start(pid):
    return procs.current().start_time(pid)


def descendants(pid):
    """(pid, start time) of every process below pid, so later signals hit only those exact processes."""
    return procs.current().descendants(pid)


def _wine_named(comm):
    return comm.endswith(".exe") or comm.startswith("wine")


def prefix_procs(prefix, since_ticks, sid):
    """Wine processes of a run that left its process group (wine services such as winedevice.exe
    outlive their parent): same session as the run (each run starts its own session, sid = run pid),
    Wine-named, started after the run. Only for prefixes inside the app's own folder.
    The Linux backend reads /proc/<pid>/stat only: reading another process's environ or cmdline can
    block forever when that process is stuck in the GPU driver."""
    if not prefix or not sid or paths.prefixes_dir() not in Path(prefix).parents:
        return []
    return procs.current().session_procs(sid, since_ticks, _wine_named)


def _signal_exact(ps, sig):
    procs.current().signal_exact(ps, hard=(sig == signal.SIGKILL))


def alive(rec):
    pid = rec.get("pid")
    if not pid or rec.get("state") != "running":
        return False
    st = _proc_start(pid)
    return st is not None and st == rec.get("pid_start")


RECORD_MAX = 1 << 20            # a run.json is a few KiB
_REC_STR = ("profile_id", "profile_name", "kind", "split", "state", "refused", "pacer_result", "frames_csv",
            "prefix", "wineserver", "guard")
_REC_BOOL = ("enabled", "hidden", "stopped_by_user", "simulated")
_REC_INT = ("exit_code", "outer_exit", "guard_pre_rc", "guard_rc")
_REC_TIME = ("started", "ended")
TIME_MAX = float(1 << 33)       # seconds since 1970: past the year 2200 is no time a run was made


def _num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)


def _summary_ok(fs):
    """A frame summary as frame_summary() makes it: {}, {frames}, or frames (2 or more), the FPS figures and the GPU
    shares, each of the right type."""
    full = {"frames", "avg_fps", "low1_fps", "max_ms", "share"}
    if not isinstance(fs, dict) or (fs and set(fs) not in ({"frames"}, full)):
        return False
    n = fs.get("frames", 0)
    if not (isinstance(n, int) and not isinstance(n, bool) and n >= (2 if len(fs) > 1 else 0)):
        return False
    if any(k in fs and not (_num(fs[k]) and fs[k] >= 0) for k in ("avg_fps", "low1_fps", "max_ms")):
        return False
    share = fs.get("share", [])
    return isinstance(share, list) and all(
        isinstance(x, dict) and set(x) == {"gpu", "pct"} and isinstance(x["gpu"], int) and not isinstance(x["gpu"], bool)
        and x["gpu"] >= 0 and _num(x["pct"]) and 0 <= x["pct"] <= 100 for x in share)


def _int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def _field_ok(k, v):
    if isinstance(v, str) and "\0" in v:
        return False
    if v is None and k != "frame_summary":
        return True
    if k in _REC_STR:
        return isinstance(v, str)
    if k in _REC_BOOL:
        return isinstance(v, bool)
    if k in _REC_INT:
        return _int(v)
    if k in _REC_TIME:
        return _num(v) and 0 <= v < TIME_MAX
    if k == "pid":
        return _int(v) and (v == 0 or 1 < v < 1 << 31)
    if k == "pid_start":
        return _num(v) and v >= 0
    if k == "frame_summary":
        return _summary_ok(v)
    return True


def _clean_record(rec, run_dir):
    """A run.json as the app wrote it, or with every known field of the wrong type left out (a damaged or
    hand-edited file); such a record gets "damaged": True and is never written back. id and dir are always the
    folder's own, and the frame log is always read from the run's folder: a record cannot point the app elsewhere."""
    d = Path(run_dir)
    bad = []
    for k in list(rec):
        if not _field_ok(k, rec[k]):
            bad.append(k)
            del rec[k]
    fc = rec.get("frames_csv")
    if fc:
        try:
            inside = Path(fc).parent.resolve() == d.resolve()
        except (OSError, RuntimeError, ValueError):
            inside = False
        if not inside:                  # a moved runs folder, or a record pointing elsewhere: this folder's file
            rec["frames_csv"] = str(d / Path(fc).name)
    rec["id"], rec["dir"] = d.name, str(d)
    if bad:
        rec["damaged"] = True
    return rec


def read_record(run_dir):
    """The run's record (run.json) as a dict, or None when there is none or it is not a JSON object. Never waits
    (see fileio.open_regular) and never reads more than RECORD_MAX bytes."""
    try:
        data = fileio.read_head(Path(run_dir) / "run.json", RECORD_MAX + 1)
        if len(data) > RECORD_MAX:
            return None
        rec = json.loads(data.decode("utf-8"))
    except (OSError, ValueError, RecursionError):
        return None
    return _clean_record(rec, run_dir) if isinstance(rec, dict) else None


def write_record(rec):
    d = Path(rec["dir"])
    fileio.atomic_write(d / "run.json", json.dumps(rec, indent=1))


def tag_from_log(log_path, tag):
    """Last integer after `tag` at the start of a line in the log's tail, or None."""
    return exit_from_log(log_path, tag)


def exit_from_log(log_path, tag=EXIT_TAG):
    try:
        tail = fileio.read_tail(log_path, 65536).decode(errors="replace")
    except OSError:
        return None
    code = None
    for line in tail.splitlines():
        if line.startswith(tag):
            try:
                code = int(line[len(tag):].strip())
            except ValueError:
                pass
    return code


def settle_dead(rec):
    """A run whose process is gone but whose record still says running (started by another app
    instance or the CLI): take the result from the log and the end time from the log's last write."""
    log = Path(rec["dir"]) / "log.txt"
    rec["state"] = "stopped" if rec.get("stopped_by_user") else "ended"
    if rec.get("exit_code") is None:
        rec["exit_code"] = exit_from_log(log)
    _guard_fields(rec)
    if not rec.get("ended"):
        try:
            rec["ended"] = log.stat().st_mtime
        except OSError:
            rec["ended"] = time.time()
    if not rec.get("damaged"):              # a damaged record is read, never rewritten
        try:
            write_record(rec)               # so other readers (and the next start) see the result
        except OSError:
            pass
    return rec


def _refused_from_log(log_path):
    try:
        head = fileio.read_head(log_path, 4096).decode("utf-8", "replace")
    except OSError:
        return ""
    for line in head.splitlines():
        if line.startswith(REFUSED_TAG):
            return line[len(REFUSED_TAG):].strip()
    return ""


def _guard_fields(rec):
    log = Path(rec["dir"]) / "log.txt"
    rec["guard_pre_rc"] = tag_from_log(log, GUARD_PRE_TAG)
    rec["guard_rc"] = tag_from_log(log, GUARD_TAG)
    why = _refused_from_log(log)
    if why:
        rec["state"], rec["refused"] = "refused", why
    rec["pacer_result"] = pacer_from_logs(rec["dir"])
    rec["frame_summary"] = _frame_summary(rec)
    return rec


DERIVED = ("guard_pre_rc", "guard_rc", "pacer_result", "frame_summary")


def _frame_summary(rec):
    from . import live          # live imports the bench sampler; only needed here
    f = rec.get("frames_csv") or ""
    return live.frame_summary(f) if f else {}


PACER_RX = re.compile(r"O2G: (pacer [^\r\n]*)")


def pacer_from_logs(run_dir):
    """The render build's last 'O2G: pacer ...' line (start line, or the held-presents summary at the
    end), from log.txt and the DXVK logs in the run folder; '' if none."""
    best = (0.0, "")
    for f in [Path(run_dir) / "log.txt"] + sorted(Path(run_dir).glob("*_d3d11.log")) + sorted(Path(run_dir).glob("*_dxgi.log")):
        try:
            text = fileio.read_tail(f, 256 << 10).decode("utf-8", "replace")
        except OSError:
            continue
        found = PACER_RX.findall(text)
        if not found:
            continue
        held = [x for x in found if " presents held" in x]
        line = (held or found)[-1].strip()
        score = (2.0 if held else 1.0)
        if score > best[0]:
            best = (score, line)
    return best[1]


def list_runs(limit=60):
    d = paths.runs_dir()
    if not d.is_dir():
        return []
    out = []
    for sub in sorted(d.iterdir(), reverse=True):
        rec = read_record(sub) if sub.is_dir() else None
        if rec:
            if rec.get("state") == "running" and not alive(rec):
                settle_dead(rec)
            elif rec.get("state") != "running" and any(k not in rec for k in DERIVED):
                _guard_fields(rec)          # older records: guard, pacer and frame results read once, then kept
                if not rec.get("damaged"):
                    try:
                        write_record(rec)
                    except OSError:
                        pass
            out.append(rec)
        if len(out) >= limit:
            break
    return out


class Runner:
    """Starts plans and watches the process it started (one waiter thread per run)."""

    def __init__(self, on_change=None, backend=None):
        self.on_change = on_change or (lambda rec: None)
        self.px = backend or procs.current()      # process backend (procs.py); tests pass a fake one
        self._procs = {}
        self._lock = threading.Lock()

    def start(self, pl, profile):
        if pl.errors:
            raise ValueError("; ".join(pl.errors))
        pl.run_dir.mkdir(parents=True, exist_ok=True)
        fileio.atomic_write(pl.run_dir / "run.sh", pl.script)
        fileio.atomic_write(pl.run_dir / "game.sh", pl.inner)
        fileio.atomic_write(pl.run_dir / "env.txt", "".join(f"{k}={v}\n" for k, v in pl.shown_env.items()))
        fileio.atomic_write(pl.run_dir / "argv.txt", " ".join(shlex.quote(a) for a in pl.argv) + "\n")
        proc = self.px.spawn(pl.argv, pl.env, pl.run_dir, pl.run_dir / "log.txt")
        rec = {
            "id": pl.run_id, "dir": str(pl.run_dir), "profile_id": profile.id, "profile_name": profile.name,
            "kind": profile.kind, "enabled": profile.enabled, "split": profile.split,
            "hidden": profile.hidden or profile.kind == "test",
            "frames_csv": pl.frames_csv, "prefix": pl.prefix, "wineserver": pl.wineserver,
            "guard": pl.guard, "guard_pre_rc": None, "guard_rc": None,
            "pid": proc.pid, "pid_start": self.px.start_time(proc.pid), "started": time.time(),
            "ended": None, "exit_code": None, "state": "running", "stopped_by_user": False,
        }
        write_record(rec)
        with self._lock:
            self._procs[pl.run_id] = (proc, rec)
        threading.Thread(target=self._wait, args=(proc, rec), daemon=True, name=f"wait-{pl.run_id}").start()
        self.on_change(rec)
        return rec

    def _wait(self, proc, rec):
        rc = proc.wait()
        # wine services of an app-made prefix can outlive the run; end them too
        self.px.signal_exact(self._prefix_procs(rec, rec.get("pid_start") or 0))
        logged = exit_from_log(Path(rec["dir"]) / "log.txt")
        rec["exit_code"] = logged if logged is not None else rc
        rec["outer_exit"] = rc
        rec["ended"] = time.time()
        rec["state"] = "stopped" if rec.get("stopped_by_user") else "ended"
        _guard_fields(rec)
        write_record(rec)
        with self._lock:
            self._procs.pop(rec["id"], None)
        self.on_change(rec)

    def _prefix_procs(self, rec, since):
        pfx, sid = rec.get("prefix"), rec.get("pid")
        if not pfx or not sid or paths.prefixes_dir() not in Path(pfx).parents:
            return []
        return self.px.session_procs(sid, since, _wine_named)

    def alive(self, rec):
        pid = rec.get("pid")
        st = self.px.start_time(pid) if pid and rec.get("state") == "running" else None
        return st is not None and st == rec.get("pid_start")

    def stop(self, rec, grace=5.0):
        """SIGTERM the run's own process group, SIGKILL after grace, then stop its Wine prefix."""
        with self._lock:
            mine = self._procs.get(rec["id"])
        if mine:
            rec = mine[1]                 # the waiter thread's own record object
        pid = rec.get("pid")
        if not pid or not (mine or self.alive(rec)):
            return False
        rec["stopped_by_user"] = True
        write_record(rec)

        px = self.px

        def _do():
            start = rec.get("pid_start") or 0
            ours = ([(pid, start)] if px.start_time(pid) == start else []) + px.descendants(pid) \
                + self._prefix_procs(rec, start)
            px.end_group(pid)
            px.signal_exact(ours)
            t0 = time.time()
            while time.time() - t0 < grace and any(px.start_time(p) == s for p, s in ours):
                time.sleep(0.1)
            ws, pfx = rec.get("wineserver"), rec.get("prefix")
            if ws and pfx and Path(ws).is_file():
                px.run_quiet([ws, "-k"], {**os.environ, "WINEPREFIX": pfx}, timeout=15)
            # whatever ignored SIGTERM (gamescope's reaper does), plus late wine services
            left = [(p, s) for p, s in ours if px.start_time(p) == s] + self._prefix_procs(rec, start)
            if rec.get("guard"):
                # run.sh traps SIGTERM and still runs the guard's post check; let it finish
                # (the guard call has its own timeout). Its program children are still killed.
                left = [(p, s) for p, s in left if p != pid]
            px.signal_exact(left, hard=True)
            if not mine:                          # adopted run (app restarted): no waiter thread
                rec["state"], rec["ended"] = "stopped", time.time()
                write_record(rec)
                self.on_change(rec)
        threading.Thread(target=_do, daemon=True).start()
        return True

    def active(self):
        with self._lock:
            return [r for _, r in self._procs.values()]
