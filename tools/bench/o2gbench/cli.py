# SPDX-License-Identifier: MIT
"""o2g-bench: run a command, sample both GPUs at 10 Hz, read frame times, write a METRICS.md summary.

  o2g-bench gpus                                    list GPUs (index, name, PCI, free VRAM, link)
  o2g-bench run [options] -- <command...>           run + sample + summarize
  o2g-bench summarize RUNDIR [options]              rebuild summary.json from gpu.csv + frames
  o2g-bench compare BASE.json OTHER.json [...]      print speedup of OTHER vs BASE (e.g. 1 GPU vs AFR)
  o2g-bench selftest [--afrtest PATH --gpu N]       unit tests + end-to-end runs with a synthetic load
Placeholders in the command: {RUNDIR} {APPDIR} {FRAMES} {GPUIDX} {PCI}. See tools/bench/README.md.
"""
import argparse
import csv
import datetime
import glob
import json
import os
import re
import shutil
import signal
import subprocess
import threading
import sys
import time

from . import frames as fr
from . import guard as gd
from . import sysfs as sf
from . import nvml as nv
from . import report, stats

SCHEMA = "o2g-bench-summary/1"


def redact(text):
    """Replace the home directory with ~ so summaries can be shared without personal paths."""
    home = os.path.expanduser("~")
    return text.replace(home, "~") if home and home != "/" else text


def _proc_name(pid):
    """Process name from /proc/<pid>/stat (never cmdline/environ: those reads can block forever
    behind a process stuck in the GPU driver)."""
    try:
        with open(f"/proc/{int(pid)}/stat") as f:
            raw = f.read()
        return raw[raw.index("(") + 1:raw.rindex(")")]
    except (OSError, ValueError):
        return "?"


def _run_bounded(argv, timeout=10):
    """stdout of argv, or None if it did not finish in time. The wait happens on a daemon thread,
    so a child stuck in uninterruptible sleep (unkillable) cannot hang the runner."""
    box = {}

    def _go():
        try:
            p = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                 stdin=subprocess.DEVNULL, text=True, start_new_session=True)
            box["p"] = p
            box["out"] = p.communicate()[0]
        except Exception:
            box["out"] = None
    t = threading.Thread(target=_go, daemon=True)
    t.start()
    t.join(timeout)
    if t.is_alive():
        p = box.get("p")
        if p:
            try:
                p.kill()          # may not take effect if it is stuck in the driver; we do not wait
            except OSError:
                pass
        return None
    return box.get("out")


def proc_list_enabled():
    """The process list is OFF unless O2G_PROC_LIST=1, and O2G_BENCH_PROCS=0 always turns it off:
    listing GPU processes can block forever while a process is stuck in the driver (a timeout alone
    does not help: such a child cannot be killed)."""
    if os.environ.get("O2G_BENCH_PROCS", "") == "0":
        return False
    return os.environ.get("O2G_PROC_LIST", "") == "1"


def gpu_processes(nvml):
    """Compute processes holding VRAM (names only, no paths), only with O2G_PROC_LIST=1. nvidia-smi
    gives pids and memory; names come from /proc/<pid>/stat. Empty when off, missing or no answer."""
    if not proc_list_enabled() or not shutil.which("nvidia-smi"):
        return []
    out = _run_bounded(["nvidia-smi", "--query-compute-apps=gpu_bus_id,pid,used_memory",
                        "--format=csv,noheader,nounits"], timeout=10)
    if not out:
        return []
    pci_to_idx = {nvml.pci(i): i for i in range(nvml.count())}
    procs = []
    for line in out.splitlines():
        parts = [p.strip() for p in line.split(",")]
        if len(parts) < 3:
            continue
        try:
            mib = float(parts[2])
        except ValueError:
            mib = None
        procs.append({"gpu": pci_to_idx.get(nv.normalize_pci(parts[0]), -1),
                      "name": _proc_name(parts[1]) if parts[1].isdigit() else "?", "used_mib": mib})
    return procs


def resolve_gpu(spec, nvml):
    """'all'/'both' -> None (no pin); index or PCI address -> (index, pci)."""
    if spec in (None, "", "all", "both"):
        return None
    pcis = [nvml.pci(i) for i in range(nvml.count())]
    if spec.isdigit():
        i = int(spec)
        if i >= len(pcis):
            raise SystemExit(f"--gpu {spec}: only {len(pcis)} GPUs")
        return i, pcis[i]
    want = nv.normalize_pci(spec if spec.count(":") == 2 else "0000:" + spec)
    if want in pcis:
        return pcis.index(want), want
    raise SystemExit(f"--gpu {spec}: no GPU with that PCI address ({', '.join(pcis)})")


def pin_env(idx, pci):
    # Verified by the baseline harness on two identical cards: Mesa's device-select layer then shows
    # only this GPU to Vulkan apps, DXVK and gamescope. Name filters cannot tell the two cards apart.
    return {"DRI_PRIME": nv.dri_prime_value(pci), "MESA_VK_DEVICE_SELECT_FORCE_DEFAULT_DEVICE": "1",
            "CUDA_VISIBLE_DEVICES": str(idx), "O2G_GPU": str(idx)}


def fill(arg, ph):
    return re.sub(r"\{(RUNDIR|APPDIR|FRAMES|GPUIDX|PCI)\}", lambda m: ph[m.group(1)], arg)


def _stop_group(p, grace):
    """SIGINT, then SIGTERM, then SIGKILL to the command's process group."""
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(p.pid, sig)
        except ProcessLookupError:
            return
        try:
            p.wait(timeout=grace)
            return
        except subprocess.TimeoutExpired:
            continue


def find_mangohud_log(rundir):
    logs = [p for p in glob.glob(os.path.join(rundir, "**", "*.csv"), recursive=True)
            if not p.endswith("_summary.csv") and os.path.basename(p) not in ("gpu.csv", "frames.csv")]
    return max(logs, key=os.path.getmtime) if logs else None


SIMULATED_NOTE = "SIMULATED: the frames come from a model (o2g_simrun), not from a GPU; not a measurement"


def simulated_app(appdir):
    """True when the command wrote a simulated run (docs/rehearsal.md): a SIMULATED file, or
    "simulated": true in its summary.json."""
    if os.path.exists(os.path.join(appdir, "SIMULATED")):
        return True
    try:
        with open(os.path.join(appdir, "summary.json")) as f:
            return json.load(f).get("simulated") is True
    except (OSError, ValueError, AttributeError):
        return False


def build_summary(label, rundir, gpu_rows, frames, meta, args):
    """Combine frame stats and GPU stats into the METRICS.md summary dict."""
    s = {"schema": SCHEMA, "label": label}
    t_start, t_end = meta["t_start_ns"], meta["t_end_ns"]
    skip = args.skip_seconds
    notes = list(meta.get("notes") or [])
    gwin = (t_start + int(skip * 1e9), t_end)
    if frames is not None and len(frames) > 1:
        if frames.absolute and not (t_start - 5e9 <= frames.present_ns[0] <= t_end + 5e9):
            notes.append("frame timestamps are not CLOCK_MONOTONIC of this run; GPU window = command runtime")
            frames.absolute = False
        f = frames.skip_seconds(skip) if (skip > 0 and not frames.absolute) else frames
        if frames.absolute:
            f = frames.window(t_start + int(skip * 1e9), None)
            if len(f) > 1:
                gwin = (f.present_ns[0], f.present_ns[-1])
        st = stats.frame_stats(f.intervals_ms(), f.gpu)
        if "error" in st:
            s["frames_error"] = st["error"]
            s["frames"] = st["frames"]
        else:
            s.update(st)
        meta["frames_kept"] = len(f)
    else:
        s["frames_error"] = "no frames" if frames is not None else "frame source none"
    g = stats.gpu_stats(gpu_rows, *gwin)
    idle = stats.gpu_stats(gpu_rows, meta["t_idle_ns"], t_start) if meta.get("t_idle_ns") else {}
    for k, d in g.items():
        info = meta["gpu_info"].get(k, {})
        d["name"] = info.get("name")
        d["idle_util_avg"] = (idle.get(k) or {}).get("util_avg")
        d["idle_mem_used_mib"] = (idle.get(k) or {}).get("mem_used_avg_mib")
        d["vram_free_before_mib"] = info.get("free_mib")
        d["pcie_link_max"] = info.get("link_max")
    gnv = meta.get("gpu_nvml") or {}
    for k, d in g.items():
        if meta.get("gpu_data") == "sysfs" or gnv.get(k) is False:   # no NVML for this GPU
            d["not_measured"] = list(sf.NOT_MEASURED)
    s["gpus"] = g
    pinned = meta.get("pinned")
    fpg = [int(x) for x in (s.get("frames_per_gpu") or {}) if int(x) >= 0]
    mode = args.mode or ("afr" if len(fpg) > 1 else "single")
    used = [pinned] if pinned is not None else (sorted(fpg) or list(range(len(meta["gpu_info"]))))
    s["config"] = {"mode": mode, "gpus": used, "resolution": args.resolution, "scene": args.scene,
                   "pin": "mesa-device-select" if pinned is not None else "none"}
    s["driver"] = meta.get("driver")
    s["run"] = {k: meta.get(k) for k in ("command", "exit_code", "timed_out", "wall_s", "frame_source",
                                          "frames_kept", "sampler_hz_target", "sampler_cpu_pct",
                                          "sampler_overruns", "pcie_source", "gpu_data", "gpu_nvml",
                                          "gpu1_interval_ms", "nvml_min_interval_ms", "nvml_calls",
                                          "created_utc")}
    s["run"]["skip_s"] = skip
    gmeta = meta.get("guard") or {}
    s["run"]["guard"] = gmeta.get("path")
    s["run"]["guard_pre_rc"] = gmeta.get("pre_rc")
    s["run"]["guard_post_rc"] = gmeta.get("post_rc")
    notes.append(f"guard rc={gmeta.get('post_rc')}" if gmeta.get("path") else "guard: none (--no-guard)")
    s["env"] = {"gpu_processes": meta.get("gpu_processes") or []}
    if meta.get("gpu_processes", []) is None:
        notes.append("gpu process list: off (O2G_PROC_LIST=1 turns it on)")
    for p in s["env"]["gpu_processes"]:
        if "llama" in (p.get("name") or "").lower():
            notes.append(f"{p['name']} holds {p['used_mib']:.0f} MiB on GPU{p['gpu']} (its load, if any, is in the samples)")
    for k, d in g.items():
        if (d.get("idle_util_avg") or 0) >= 20:
            notes.append(f"GPU{k} was {d['idle_util_avg']:.0f}% busy before the command started (desktop or other apps)")
    if meta.get("simulated"):
        s["simulated"] = True
        s["driver"] = "SIMULATED (no GPU)"
        notes.insert(0, SIMULATED_NOTE)
    s["notes"] = notes
    return s


def write_outputs(rundir, s):
    with open(os.path.join(rundir, "summary.json"), "w") as f:
        json.dump(s, f, indent=1, default=lambda o: None)
        f.write("\n")
    txt = report.summary_text(s)
    with open(os.path.join(rundir, "summary.txt"), "w") as f:
        f.write(txt + "\n")
    return txt


def cmd_run(a, quiet=False):
    if not a.command:
        raise SystemExit("usage: o2g-bench run [options] -- <command...>")
    cmd = a.command[1:] if a.command[0] == "--" else a.command
    guard = gd.resolve(getattr(a, "guard", None), getattr(a, "no_guard", False))
    gd.check_stop(guard)
    no_nvml = bool(getattr(a, "no_nvml", False))
    if no_nvml and a.frames == "mangohud":
        raise SystemExit("--no-nvml with --frames mangohud refused: MangoHud loads NVML itself for its GPU "
                         "stats. Use the program's own frame file (--frames o2g/auto).")
    # NVML for GPU1 only when asked, at the cleared rate or slower (docs/nvml-policy.md); refused here,
    # before the guard and before NVML is loaded
    gpu1_ms = float(getattr(a, "gpu1_interval_ms", 0) or 0)
    nvml_min_ms = float(getattr(a, "nvml_min_ms", nv.MIN_NVML_INTERVAL_MS) or nv.MIN_NVML_INTERVAL_MS)
    why = nv.check_gpu1_interval(gpu1_ms, nvml_min_ms)
    if why:
        raise SystemExit(f"--gpu1-interval-ms refused: {why}")
    gpu1_nvml = gpu1_ms > 0 and not no_nvml
    gpu1_s = gpu1_ms / 1000.0
    label = a.label or re.sub(r"[^A-Za-z0-9._-]+", "-", os.path.basename(cmd[0]))[:40]
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    rundir = os.path.abspath(a.out or os.path.join("bench-runs", f"{stamp}-{label}"))
    appdir = os.path.join(rundir, "app")
    os.makedirs(appdir, exist_ok=True)
    guard_pre = guard_post = None
    if guard:                                   # before anything touches the GPUs, NVML included
        guard_pre, out = gd.call(guard, "pre", rundir)
        if guard_pre != 0:
            raise gd.GuardError(f"GPU guard refused the run (pre rc={guard_pre}): {out}")
    # --no-nvml: NVML is never loaded; otherwise NVML for GPU0, for GPU1 only with --gpu1-interval-ms
    nvml = sf.SysfsGpus() if no_nvml else nv.Nvml(gpu1_nvml=gpu1_nvml, pcie_gpu1=gpu1_nvml and a.gpu1_pcie_counters)
    gpu_info = {}
    for i in range(nvml.count()):
        m = nvml.mem(i)                                   # sysfs: None, no memory read
        gm, wm = nvml.link_max(i)
        gpu_info[str(i)] = {"name": nvml.name(i), "free_mib": round(m.get("free_mib", 0)) if m else None,
                            "link_max": f"Gen{gm} x{wm}", "pci": nvml.pci(i)}
    pin = resolve_gpu(a.gpu, nvml)
    frames_path = os.path.abspath(a.frames_file) if a.frames_file else os.path.join(appdir, "frames.csv")
    ph = {"RUNDIR": rundir, "APPDIR": appdir, "FRAMES": frames_path,
          "GPUIDX": str(pin[0]) if pin else "", "PCI": pin[1] if pin else ""}
    cmd = [fill(c, ph) for c in cmd]
    env = dict(os.environ)
    env["O2G_FRAMES_CSV"] = frames_path  # programs that support it write METRICS frames here
    if pin:
        env.update(pin_env(*pin))
    notes = []
    if a.frames == "mangohud":
        env["MANGOHUD"] = "1"
        # keep logging on: in MangoHud 0.8.x no_display also turns logging off (found by the baseline harness)
        env["MANGOHUD_CONFIG"] = (f"output_folder={appdir},autostart_log={max(1, int(a.skip_seconds))},log_interval=0,"
                                  f"log_duration={int(a.duration or 60)}" + (f",{a.mangohud_config}" if a.mangohud_config else ""))
    if a.min_free_mib:
        for k, d in gpu_info.items():
            if d["free_mib"] is not None and d["free_mib"] < a.min_free_mib:
                notes.append(f"GPU{k} had only {d['free_mib']} MiB free VRAM before the run (< {a.min_free_mib})")
    procs = gpu_processes(nvml) if (proc_list_enabled() and not no_nvml) else None
    if no_nvml:
        notes.append("util/VRAM/power NOT MEASURED (--no-nvml: sysfs only, PCIe link and AER)")
    elif not gpu1_nvml and nvml.count() > 1:
        notes.append("GPU1: util/VRAM/power NOT MEASURED (no NVML to GPU1 unless --gpu1-interval-ms; "
                     "PCIe link and AER from sysfs)")
    # sysfs reads make no driver call: every GPU without NVML at --hz (its link state from the port above,
    # at most once a second). NVML: GPU0 at --hz, the others every --gpu1-interval-ms when asked
    sampler = nv.Sampler(nvml, hz=a.hz, other_period_s=gpu1_s if gpu1_nvml else None)
    sampler.start()
    t_idle = time.monotonic_ns()
    time.sleep(max(0.0, a.idle_seconds))
    log = open(os.path.join(rundir, "stdout.log"), "wb")
    t_start = time.monotonic_ns()
    c0 = time.process_time()
    try:
        p = subprocess.Popen(cmd, env=env, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                             start_new_session=True)
    except OSError as e:
        sampler.stop()
        raise SystemExit(f"cannot start {cmd[0]}: {e}")
    timed_out = False
    try:
        limit = a.duration if a.duration else a.timeout
        try:
            p.wait(timeout=limit)
        except subprocess.TimeoutExpired:
            timed_out = not a.duration
            _stop_group(p, 3)
    except KeyboardInterrupt:
        _stop_group(p, 3)
        notes.append("interrupted by Ctrl-C")
    t_end = time.monotonic_ns()
    sampler.stop()
    log.close()
    if guard:
        guard_post, out = gd.call(guard, "post", rundir)
        if guard_post:
            notes.append(f"GPU guard post said: {out[:300]}")
    wall = (t_end - t_start) / 1e9
    rows = sampler.sorted_rows()
    nv.write_gpu_csv(os.path.join(rundir, "gpu.csv"), rows)
    cpu_pct = 100.0 * sum(sampler.cpu_s) / max(1e-9, (t_end - t_idle) / 1e9)
    frames, source = None, a.frames
    if a.frames != "none":
        path = find_mangohud_log(appdir) if a.frames == "mangohud" else frames_path
        if path and os.path.exists(path):
            fmt = "auto" if a.frames in ("auto", "mangohud") else a.frames
            try:
                frames = fr.read_frames(path, fmt, gpu=pin[0] if pin else -1)
            except ValueError as e:   # a broken frame file must not lose the run's other results
                notes.append(f"frame file unreadable ({redact(path)}): {str(e)[:200]}")
            if frames is not None:
                source = frames.source
                frames.write_metrics_csv(os.path.join(rundir, "frames.csv"))
        else:
            notes.append(f"no frame file found ({redact(path or appdir)})")
    meta = {"t_idle_ns": t_idle, "t_start_ns": t_start, "t_end_ns": t_end, "gpu_info": gpu_info,
            "pinned": pin[0] if pin else None, "driver": nvml.driver_version(), "notes": notes,
            "command": redact(" ".join(cmd)), "exit_code": p.returncode, "timed_out": timed_out,
            "wall_s": round(wall, 3), "frame_source": source, "sampler_hz_target": a.hz,
            "sampler_cpu_pct": round(cpu_pct, 2), "sampler_overruns": sum(sampler.overruns),
            "pcie_source": {str(i): v for i, v in enumerate(nvml.pcie_source)},
            "gpu_data": "sysfs" if no_nvml else "nvml",
            "gpu_nvml": {str(i): (not no_nvml) and nvml.has_nvml(i) for i in range(nvml.count())},
            "gpu1_interval_ms": round(gpu1_ms) if gpu1_nvml else 0, "nvml_min_interval_ms": round(nvml_min_ms),
            "nvml_calls": None if no_nvml else nvml.nvml_calls(),
            "gpu_processes": procs, "guard": {"path": redact(guard) if guard else None, "pre_rc": guard_pre,
                                              "post_rc": guard_post},
            "created_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
            "simulated": simulated_app(appdir)}
    with open(os.path.join(rundir, "run-meta.json"), "w") as f:
        json.dump(meta, f, indent=1)
    s = build_summary(label, rundir, rows, frames, meta, a)
    txt = write_outputs(rundir, s)
    if not quiet:
        print(txt)
        print(f"\nwrote {redact(rundir)}/{{summary.json,summary.txt,gpu.csv,frames.csv,stdout.log}}")
        print(f"guard rc={guard_post if guard else 'none (--no-guard)'}")
        if p.returncode not in (0, None) or timed_out:
            print(f"command exit code {p.returncode}{' (timed out)' if timed_out else ''}; last output lines:")
            with open(os.path.join(rundir, "stdout.log"), "rb") as f:
                print(redact(b"".join(f.readlines()[-10:]).decode(errors="replace")))
    return rundir, s


def cmd_summarize(a):
    rundir = a.rundir
    with open(os.path.join(rundir, "run-meta.json")) as f:
        meta = json.load(f)
    with open(os.path.join(rundir, "gpu.csv"), newline="") as f:
        rows = list(csv.DictReader(f))
    fpath = a.frames_file or os.path.join(rundir, "frames.csv")
    frames = fr.read_frames(fpath, a.frames if a.frames != "auto" else "auto",
                            gpu=meta.get("pinned") if meta.get("pinned") is not None else -1) if os.path.exists(fpath) else None
    if frames is not None and meta.get("frame_source") not in (None, "o2g") and not a.frames_file:
        frames.absolute = False  # frames.csv was rebuilt from per-frame ms: relative timestamps
        frames.source = meta.get("frame_source")
    s = build_summary(a.label or os.path.basename(os.path.normpath(rundir)), rundir, rows, frames, meta, a)
    print(write_outputs(rundir, s))


def load_summary(path):
    if os.path.isdir(path):
        path = os.path.join(path, "summary.json")
    with open(path) as f:
        return json.load(f)


def cmd_compare(a):
    base = load_summary(a.base)
    results = []
    for o in a.other:
        other = load_summary(o)
        c = stats.compare(base, other, a.noise_pct)
        results.append(c)
        if not a.json:
            print(report.compare_text(base, other, c))
            print()
    if a.json:
        print(json.dumps(results if len(results) > 1 else results[0], indent=1))
    return results


def cmd_table(a):
    sums = [load_summary(p) for p in a.runs]
    txt = report.results_table(sums, a.base, a.noise_pct)
    print(txt)
    if a.out:
        with open(a.out, "w") as f:
            f.write(txt + "\n")


def cmd_gpus(a):
    vm = gd.gpu1_in_vm(os.environ.get("O2G_GPU_GUARD") or None)
    # GPU1 from sysfs only, unless --gpu1-nvml; not at all while it is handed to a virtual machine
    nvml = nv.Nvml(gpu1_nvml=a.gpu1_nvml, gpu0_only=vm)
    print(f"driver {nvml.driver_version()}")
    if vm:
        print(f"GPU1 is handed to a virtual machine ({os.path.basename(gd.vm_file_set(os.environ.get('O2G_GPU_GUARD') or None))} is set): not listed, not read")
    for i in range(nvml.count()):
        m = nvml.mem(i) or {}
        r = nvml.sample(i)
        gm, wm = nvml.link_max(i)
        vram = f"free {m['free_mib']:.0f}/{m['total_mib']:.0f} MiB" if m else "VRAM not measured (no NVML)"
        util = f"util {r['util_pct']}%" if r["util_pct"] is not None else "util not measured"
        print(f"GPU{i}  {nvml.name(i)}  pci {nvml.pci(i)}  {vram}  {util}"
              f"  link Gen{r['pcie_gen']} x{r['pcie_width']} (max Gen{gm} x{wm})")
    print(f"NVML calls: {nvml.nvml_calls()}")
    if not proc_list_enabled():
        print("  (GPU process list off; O2G_PROC_LIST=1 turns it on)")
    for p in gpu_processes(nvml):
        print(f"  process on GPU{p['gpu']}: {p['name']} {p['used_mib']} MiB")


def add_run_opts(ap):
    ap.add_argument("--label", help="name of this run (default: command name)")
    ap.add_argument("--out", help="run folder (default ./bench-runs/<time>-<label>)")
    ap.add_argument("--gpu", default="all", help="all (no pin) | GPU index | PCI address; pins Vulkan via Mesa device-select")
    ap.add_argument("--frames", default="auto", choices=["auto", "o2g", "gpuload", "mangohud", "plain", "none"],
                    help="frame-time source format (auto detects from the header)")
    ap.add_argument("--mangohud-config", help="extra MangoHud settings appended to MANGOHUD_CONFIG, e.g. pci_dev=0000:07:00.0")
    ap.add_argument("--frames-file", help="frame file the command writes (default {APPDIR}/frames.csv = {FRAMES})")
    ap.add_argument("--skip-seconds", type=float, default=0.0, help="drop frames and GPU samples of the first N s (warm-up)")
    ap.add_argument("--duration", type=float, help="stop the command after N s (SIGINT, then TERM, then KILL)")
    ap.add_argument("--timeout", type=float, default=300, help="kill the command after N s (default 300)")
    ap.add_argument("--hz", type=float, default=10.0, help="GPU0 sample rate (default 10); every GPU with --no-nvml")
    ap.add_argument("--gpu1-interval-ms", type=float, default=0,
                    help="NVML sampling period of every GPU except GPU0; default 0 = no NVML call to them (sysfs "
                         "only: PCIe link from the port above, AER); below --nvml-min-ms refused (docs/nvml-policy.md)")
    ap.add_argument("--nvml-min-ms", type=float, default=5000,
                    help="the shortest GPU1 NVML interval allowed (default 5000, the rate the bring-up has cleared)")
    ap.add_argument("--gpu1-pcie-counters", action="store_true",
                    help="with --gpu1-interval-ms: also NVML's PCIe traffic counters for GPU1 (off by default)")
    ap.add_argument("--no-nvml", action="store_true",
                    help="never load NVML, no nvidia-smi, no process list: GPU data from sysfs only (PCIe link, "
                         "AER); util/VRAM/power NOT MEASURED; not with --frames mangohud")
    ap.add_argument("--idle-seconds", type=float, default=1.0, help="sample this long before launch (background load)")
    ap.add_argument("--min-free-mib", type=float, default=1024, help="note GPUs with less free VRAM than this")
    ap.add_argument("--mode", choices=["single", "afr"], help="config.mode (default: afr if frames come from 2+ GPUs)")
    ap.add_argument("--scene", help="config.scene label")
    ap.add_argument("--resolution", help="config.resolution, e.g. 2560x1440")
    ap.add_argument("--guard", help="GPU guard run as `<guard> pre|post <run folder>` (default $O2G_GPU_GUARD)")
    ap.add_argument("--no-guard", action="store_true", help="run without a GPU guard (must be explicit)")


def main(argv=None):
    ap = argparse.ArgumentParser(prog="o2g-bench", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    gp = sub.add_parser("gpus", help="list GPUs (GPU1 from sysfs only unless --gpu1-nvml)")
    gp.add_argument("--gpu1-nvml", action="store_true", help="also ask NVML about GPU1 (one read)")
    r = sub.add_parser("run", help="run a command and measure it")
    add_run_opts(r)
    r.add_argument("command", nargs=argparse.REMAINDER)
    sm = sub.add_parser("summarize", help="rebuild summary.json for a run folder")
    sm.add_argument("rundir")
    add_run_opts(sm)
    c = sub.add_parser("compare", help="compare summaries (first = baseline)")
    c.add_argument("base")
    c.add_argument("other", nargs="+")
    c.add_argument("--noise-pct", type=float, default=3.0, help="changes below this are 'within noise' (default 3)")
    c.add_argument("--json", action="store_true")
    tb = sub.add_parser("table", help="one markdown table for several runs with speedups")
    tb.add_argument("runs", nargs="+", help="summary.json files or run folders")
    tb.add_argument("--base", type=int, default=0, help="index of the reference run (default 0)")
    tb.add_argument("--noise-pct", type=float, default=3.0)
    tb.add_argument("--out", help="also write the table to this file")
    t = sub.add_parser("selftest", help="unit tests + end-to-end runs with a synthetic load")
    t.add_argument("--afrtest", help="path to a built afrtest binary: adds one short real GPU run (only when given)")
    t.add_argument("--gpu", help="GPU for that run: 0 or 1, required with --afrtest (no default)")
    t.add_argument("--keep", help="keep self-test runs in this folder")
    t.add_argument("--guard", help="GPU guard for the runs (default $O2G_GPU_GUARD)")
    t.add_argument("--no-guard", action="store_true", help="run without a GPU guard (must be explicit)")
    a = ap.parse_args(argv)
    if a.cmd == "run":
        _, s = cmd_run(a)
        if (s.get("run", {}).get("guard_post_rc") or 0) >= gd.STOP:
            print("GPU guard says STOP: end the series and report", file=sys.stderr)
            sys.exit(gd.STOP)
    elif a.cmd == "summarize":
        cmd_summarize(a)
    elif a.cmd == "compare":
        cmd_compare(a)
    elif a.cmd == "table":
        cmd_table(a)
    elif a.cmd == "gpus":
        cmd_gpus(a)
    elif a.cmd == "selftest":
        from . import selftest
        sys.exit(selftest.run(a))
