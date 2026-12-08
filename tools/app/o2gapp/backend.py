# SPDX-License-Identifier: MIT
"""The QML-facing object: profiles, settings, runs and live data as properties, actions as slots."""
import os
import re
import subprocess
import time
from pathlib import Path

from PySide6.QtCore import QObject, Property, Signal, Slot, QTimer, QUrl
from PySide6.QtGui import QDesktopServices, QGuiApplication

from . import brand, checks, doctor, launcher, live, guide, overlay, paths, profile_io, profiles, results, safety, shortcuts, titles
from .strings import t

PAGES = ("games", "live", "runs", "titles", "settings", "health", "guide")
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


def _run_env(run_dir):
    """Variables a run was started with (its env.txt), {} if none."""
    out = {}
    try:
        for line in (Path(run_dir) / "env.txt").read_text(encoding="utf-8", errors="replace").splitlines():
            k, sep, v = line.partition("=")
            if sep:
                out[k] = v
    except OSError:
        pass
    return out


def _fmt_dur(s):
    s = int(max(0, s))
    return f"{s // 3600}:{s // 60 % 60:02d}:{s % 60:02d}" if s >= 3600 else f"{s // 60}:{s % 60:02d}"


class Backend(QObject):
    profilesChanged = Signal()
    titlesChanged = Signal()
    settingsChanged = Signal()
    runsChanged = Signal()
    gpusChanged = Signal()
    gpuStateChanged = Signal()
    liveChanged = Signal()
    pageRequested = Signal(str)
    selectRequested = Signal(str)
    toast = Signal(str, str)                 # text, kind (info | error)
    errorRaised = Signal(str, str)           # title, details: an uncaught error (o2gapp/errors.py)
    _gpuSample = Signal(list)                # from the sampler thread
    _runChanged = Signal(dict)               # from waiter threads

    def __init__(self, reduced_motion=False):
        super().__init__()
        paths.ensure()
        self._reduced = reduced_motion
        self._repairs = profiles.repair()      # broken settings/profile files moved aside, before loading
        self._profiles = []
        self._settings = profiles.load_settings()
        self._runs = []
        self._gpus = []
        self._live = {}
        self._cur = None                      # run record shown on the Live page
        self._tail = None
        self._ov = None                       # overlay model and feed of the run on the Live page
        self._ovtail = None
        self._overlay = overlay.OverlayModel(enabled=False).snapshot()
        self.runner = launcher.Runner(on_change=self._runChanged.emit)
        self._runChanged.connect(self._on_run_changed)
        self._gpuSample.connect(self._on_gpu_sample)
        self.sampler = live.GpuSampler(self._gpuSample.emit, interval=1.0, stop_file=self.stop_file,
                                       one_gpu=lambda: profiles.one_gpu(self._settings),
                                       vm_file=self.vm_file,
                                       gpu1_poll=os.environ.get("O2G_GPU1_SYSFS") == "1")
        self._gpu_state = {"state": "ok", "text": ""}
        self._titles = {"titles": [], "error": "", "file": "", "summary": {}}
        self._load_runs(adopt=True)
        self._load_titles()
        self._load_profiles()
        self._frame_timer = QTimer(self, interval=250, timeout=self._poll_frames)
        self._frame_timer.start()
        self._slow_timer = QTimer(self, interval=1000, timeout=self._slow_tick)
        self._slow_timer.start()
        self.sampler.start()
        self._update_gpu_state()
        self._update_live()

    # ---------- properties ----------
    def _get_profiles(self): return self._profiles
    def _get_settings(self): return self._settings.to_dict()
    def _get_runs(self): return self._runs
    def _get_gpus(self): return self._gpus
    def _get_live(self): return self._live
    def _get_reduced(self): return self._reduced
    def _get_gpu_error(self): return self.sampler.error
    def _get_gpu_state(self): return self._gpu_state
    def _get_overlay(self): return self._overlay

    profiles = Property("QVariantList", _get_profiles, notify=profilesChanged)
    titles = Property("QVariantMap", lambda self: self._titles, notify=titlesChanged)
    settings = Property("QVariantMap", _get_settings, notify=settingsChanged)
    runs = Property("QVariantList", _get_runs, notify=runsChanged)
    gpus = Property("QVariantList", _get_gpus, notify=gpusChanged)
    live = Property("QVariantMap", _get_live, notify=liveChanged)
    reducedMotion = Property(bool, _get_reduced, constant=True)
    gpuError = Property(str, _get_gpu_error, notify=gpuStateChanged)
    gpuState = Property("QVariantMap", _get_gpu_state, notify=gpuStateChanged)
    overlay = Property("QVariantMap", _get_overlay, notify=liveChanged)
    appName = Property(str, lambda self: brand.NAME, constant=True)
    version = Property(str, lambda self: brand.VERSION, constant=True)
    folders = Property("QVariantMap", lambda self: {
        "profiles": str(paths.profiles_dir()), "runs": str(paths.runs_dir()),
        "prefixes": str(paths.prefixes_dir()), "settings": str(paths.settings_file())}, constant=True)

    # ---------- profiles ----------
    def _load_profiles(self):
        last = {}
        for r in self._runs:
            last.setdefault(r.get("profile_id"), r)
        out = []
        tl = self._titles["titles"]
        for p in profiles.load_profiles():
            d = p.to_dict()
            r = last.get(p.id)
            d["last_run"] = self._run_summary(r) if r else ""
            d["last_ok"] = bool(r and r.get("exit_code") == 0)
            d["refusals"] = self._refusals(p)
            d["title_entries"] = titles.for_profile(p, tl)
            out.append(d)
        self._profiles = out
        self.profilesChanged.emit()

    @staticmethod
    def _refusals(p):
        try:
            return safety.refusals(p)
        except (OSError, ValueError):
            return []

    # ---------- title profiles (read-only list from the render build; titles.py) ----------
    def _load_titles(self):
        self._titles = titles.load()
        self._titles["summary"] = titles.summary(self._titles["titles"])
        self.titlesChanged.emit()

    @Slot("QVariantMap", result="QVariantList")
    def refusals(self, d):
        """Why the editor's working copy is refused for good (anti-cheat, Steam)."""
        return self._refusals(profiles.profile_from_dict(d))

    @Slot("QVariantMap", result="QVariantList")
    def titleFor(self, d):
        """The title profile entries for the editor's working copy (one per graphics API), or []."""
        return titles.for_profile(profiles.profile_from_dict(d), self._titles["titles"])

    @Slot(str, result="QVariantMap")
    def previewTitles(self, url):
        return titles.preview(self._local(url))

    @Slot(str, result="QVariantMap")
    def importTitles(self, url):
        try:
            n, errs = titles.import_file(self._local(url))
        except OSError as e:
            return {"ok": False, "count": 0, "errors": [t("toast.write_failed", reason=e.strerror or e)]}
        if not errs:
            self._load_titles()
            self._load_profiles()
            self.toast.emit(t("toast.titles_imported", n=n), "info")
        return {"ok": not errs, "count": n, "errors": errs}

    @Slot(result=str)
    def titlesExportSuggestion(self):
        d = Path.home() / "Documents"
        d = d if d.is_dir() else Path.home()
        return QUrl.fromLocalFile(str(d / f"open2gpu{titles.SUFFIX}")).toString()

    @Slot(str, result=str)
    def exportTitles(self, url):
        if not self._titles["titles"]:
            self.toast.emit(t("toast.titles_empty"), "error")
            return ""
        try:
            out = titles.export_file(self._local(url))
        except OSError as e:
            self.toast.emit(t("toast.write_failed", reason=e.strerror or e), "error")
            return ""
        self.toast.emit(t("toast.titles_exported", file=out.name), "info")
        return str(out)

    @Slot(str, result="QVariantMap")
    def newProfile(self, kind):
        p = profiles.Profile(kind=kind if kind in profiles.KINDS else "wine")
        if p.kind == "test":
            p.name, p.hidden = t("profile.new_smoke"), True
        else:
            p.name = t("profile.new_game")
        return p.to_dict()

    @Slot("QVariantMap", result="QVariantMap")
    def saveProfile(self, d):
        p = profiles.profile_from_dict(d)
        errs = profiles.save_profile(p)
        if errs:
            return {"ok": False, "errors": errs, "id": p.id}
        self._load_profiles()
        return {"ok": True, "errors": [], "id": p.id}

    # ---------- profile files (export / import; import never starts anything) ----------
    @staticmethod
    def _local(u):
        u = str(u or "")
        return QUrl(u).toLocalFile() if u.startswith("file:") else u

    @Slot(str, result=str)
    def exportSuggestion(self, pid):
        """A file URL to offer in the save dialog: ~/Documents (or ~) / <id>.open2gpu.json."""
        d = Path.home() / "Documents"
        d = d if d.is_dir() else Path.home()
        return QUrl.fromLocalFile(str(d / f"{pid}{profile_io.SUFFIX}")).toString()

    @Slot(str, str, result=str)
    def exportProfile(self, pid, url):
        p = profiles.get_profile(pid)
        if p is None:
            self.toast.emit(t("toast.export_unsaved"), "error")
            return ""
        try:
            out = profile_io.export_file(p, self._local(url))
        except OSError as e:
            self.toast.emit(t("toast.write_failed", reason=e.strerror or e), "error")
            return ""
        self.toast.emit(t("toast.exported", name=p.name, file=out.name), "info")
        return str(out)

    @Slot(str, result="QVariantMap")
    def previewImport(self, url):
        return profile_io.preview(self._local(url))

    @Slot(str, str, result="QVariantMap")
    def importProfile(self, url, mode):
        pid, errs = profile_io.import_file(self._local(url), mode)
        if pid:
            self._load_profiles()
            self.toast.emit(t("toast.imported"), "info")
        return {"id": pid, "errors": errs}

    @Slot(result="QVariantMap")
    def saveDiagnostics(self):
        """Help -> Save diagnostics: {ok, path, folder, name, error}. Reads files only."""
        from . import diagnostics
        try:
            z = diagnostics.make(sampling={"nvml_calls": self.sampler.nvml_calls(),
                                           "gpu1_nvml_ms": self.sampler.gpu1_nvml_ms})
        except diagnostics.Leak as e:
            self.toast.emit(t("toast.diag_leak"), "error")
            return {"ok": False, "path": "", "folder": "", "name": "", "error": str(e)}
        except OSError as e:
            self.toast.emit(t("toast.diag_failed", reason=e.strerror or e), "error")
            return {"ok": False, "path": "", "folder": "", "name": "", "error": str(e)}
        self.toast.emit(t("toast.saved", file=z.name), "info")
        return {"ok": True, "path": str(z), "folder": str(z.parent), "name": z.name, "error": ""}

    @Slot(str, result=bool)
    def deleteProfile(self, pid):
        ok = profiles.delete_profile(pid)
        self._load_profiles()
        return ok

    @Slot(str, bool)
    def setEnabled(self, pid, on):
        p = profiles.get_profile(pid)
        if p:
            p.enabled = on
            profiles.save_profile(p)
            self._load_profiles()

    @Slot(str, result=str)
    def pacerNote(self, v):
        return profiles.pacer_note(v)

    @Slot(result=bool)
    def pacerSent(self):
        return profiles.pacer_sent()

    @Slot("QVariantMap", result=str)
    def pacerStatus(self, d):
        return profiles.pacer_status(profiles.profile_from_dict(d), self.display_hz())

    @Slot(result="QVariantList")
    def pacerRates(self):
        auto = t("pacer.label_auto")
        return [{"value": "0", "label": auto}] + [{"value": str(v), "label": str(v)} for v in (60, 120, 144, 165, 240)]

    def display_hz(self):
        """Refresh rate of the primary screen (window mode only; 0 when unknown)."""
        try:
            from PySide6.QtGui import QGuiApplication
            scr = QGuiApplication.primaryScreen()
            return float(scr.refreshRate()) if scr else 0.0
        except Exception:
            return 0.0

    @Slot(result="QVariantList")
    def shortcuts(self):
        return shortcuts.groups()

    @Slot(result="QVariantList")
    def pacerOptions(self):
        return [{"value": v, "label": t(profiles.PACER_LABEL_KEYS[v])} for v in profiles.PACERS]

    @Slot("QVariantMap", result="QVariantList")
    def previewEnv(self, d):
        p = profiles.profile_from_dict(d)
        env = launcher.preview_env(p, self._settings, display_hz=self.display_hz())
        return [{"k": k, "v": v, "reserved": k in profiles.RESERVED} for k, v in env.items()]

    @Slot("QVariantMap", result="QVariantList")
    def validateProfile(self, d):
        return profiles.validate(profiles.profile_from_dict(d))

    @Slot("QVariantMap", result="QVariantMap")
    def fieldProblems(self, d):
        """First problem per editor field, for inline hints. Path checks included; 'settings' = Settings page."""
        p = profiles.profile_from_dict(d)
        out = {}
        pairs = profiles.problems(p)
        try:
            pairs += safety.check_fields(p, self._settings, launcher.wine_for(p, self._settings))
        except (OSError, ValueError):
            pass
        for k, m in pairs:
            out.setdefault(k, m)
        return out

    @Slot("QVariantMap", result="QVariantMap")
    def dryRun(self, d):
        """What launching the editor's working copy would run. Starts nothing, writes nothing."""
        r = launcher.dry_run(profiles.profile_from_dict(d), self._settings, display_hz=self.display_hz())
        r["text"] = launcher.dry_run_text(r)
        return r

    @Slot(str)
    def showPage(self, key):
        if key in PAGES:
            self.pageRequested.emit(key)

    @Slot(str)
    def copyText(self, text):
        cb = QGuiApplication.clipboard()
        if cb is not None:
            cb.setText(text)
            self.toast.emit(t("toast.copied"), "info")

    # ---------- settings ----------
    @Slot("QVariantMap", result="QVariantMap")
    def checkSettings(self, d):
        return checks.check_settings(profiles._coerce(profiles.Settings, d))

    @Slot(result="QVariantMap")
    def healthCheck(self):
        """Read-only machine check for the Health page (no GPU call: sysfs and files only)."""
        rows = self._repair_rows() + doctor.run(self._settings)
        state, text = doctor.summary(rows)
        return {"state": state, "summary": text, "checks": rows}

    def _repair_rows(self):
        return [{"id": "broken_file", "title": t("doctor.title_broken"), "state": checks.WARN,
                 "text": (t("doctor.broken_renamed", file=r["file"], why=r["why"], kept_as=r["kept_as"]) if r["kept_as"]
                          else t("doctor.broken_kept", file=r["file"], why=r["why"])),
                 "fix": t("doctor.fix_broken")}
                for r in self._repairs]

    @Slot(result="QVariantList")
    def startupProblems(self):
        """Files set aside at start because they could not be read: [{file, why, kept_as}]."""
        return list(self._repairs)

    @Slot(result=str)
    def errorLog(self):
        """The end of the error log (for Copy details on the error panel)."""
        from . import errors
        return errors.tail(200)

    @Slot(str, str, result="QVariantMap")
    def readResults(self, series, report_dir):
        """Results page: one test series folder and, optionally, the analyser's output folder (files only)."""
        return results.read_series(self._local(series) if series else "", self._local(report_dir) if report_dir else "")

    @Slot(result="QVariantMap")
    def resultsWords(self):
        """The Results page's own words (which test, its stage names), from strings.py: renaming the test or a
        stage is one place (res.*), whatever the plan decides after the second card is back."""
        return results.words()

    @Slot(result="QVariantMap")
    def setupGuide(self):
        """Steps of the Setup guide page (read-only: files and sysfs; no GPU call; link speeds are read
        from the PCI ports, not at all while GPU_STOP is set, and never GPU1's while GPU1_IN_VM is set)."""
        return guide.steps(self._settings)

    @Slot("QVariantMap", "QVariantMap", result="QVariantMap")
    def samplingInfo(self, d, gpu_state):
        """Settings -> GPU safety -> Sampling: how GPU readings are taken (docs/nvml-policy.md). Read-only:
        the app offers no way to turn on NVML for GPU1. gpu_state is passed so the row follows it."""
        ms = self.sampler.gpu1_nvml_ms
        st = profiles._coerce(profiles.Settings, d)
        stop = checks.stop_file_state(st).get("set")
        vm = checks.gpu1_vm_state(st).get("set")
        if stop:
            parts = [t("settings.sampling_stop")]
        elif vm:
            parts = [t("settings.sampling_vm")]
        else:
            parts = [t("settings.sampling_gpu1_on", ms=ms) if ms else t("settings.sampling_default")]
        parts.append(t("settings.sampling_no_switch", min_s=live.MIN_NVML_INTERVAL_MS // 1000))
        return {"state": "warn" if stop or vm else "ok", "text": " ".join(parts), "gpu1_nvml_ms": ms}

    @Slot("QVariantMap", result="QVariantMap")
    def stopFileState(self, d):
        return checks.stop_file_state(profiles._coerce(profiles.Settings, d))

    @Slot("QVariantMap", result="QVariantMap")
    def gpu1VmState(self, d):
        return checks.gpu1_vm_state(profiles._coerce(profiles.Settings, d))

    @Slot("QVariantMap", result="QVariantList")
    def saveSettings(self, d):
        s = profiles._coerce(profiles.Settings, d)
        errs = []
        if s.dxvk_dlls and not (Path(s.dxvk_dlls).expanduser() / "d3d11.dll").is_file():
            errs.append(t("settings.no_dll"))
        if s.wine and not Path(s.wine).expanduser().is_file():
            errs.append(t("settings.no_wine"))
        if s.smoke_exe and not Path(s.smoke_exe).expanduser().is_file():
            errs.append(t("settings.no_smoke"))
        profiles.save_settings(s)
        self._settings = s
        self.settingsChanged.emit()
        return errs

    # ---------- runs ----------
    def _run_summary(self, r):
        if not r:
            return ""
        when = time.strftime("%b %d %H:%M", time.localtime(r.get("started", 0)))
        st = r.get("state")
        if st == "running":
            return t("run.running_since", time=time.strftime("%H:%M", time.localtime(r.get("started", 0))))
        code = r.get("exit_code")
        res = (t("run.stopped") if st == "stopped" else t("run.not_started") if st == "refused"
               else (t("run.ok") if code == 0 else t("run.exit", code=code)))
        g = r.get("guard_rc")
        if g is not None and g >= 3:
            res += " · " + t("run.guard_stop")
        elif g == 2:
            res += " · " + t("run.guard_rc2")
        return f"{when} · {res}"

    def _load_runs(self, adopt=False):
        recs = launcher.list_runs()
        ours = {r["id"] for r in self.runner.active()}
        out = []
        for r in recs:
            if r["id"] in ours:
                r = next(a for a in self.runner.active() if a["id"] == r["id"])
            started = r.get("started") or 0
            end = r.get("ended") or (time.time() if r.get("state") == "running" else started)
            out.append({**r, "summary": self._run_summary(r), "duration": _fmt_dur(end - started),
                        "when": time.strftime("%b %d, %H:%M:%S", time.localtime(started))})
        self._runs = out
        self.runsChanged.emit()
        if adopt or self._cur is None:
            alive = [r for r in recs if r.get("state") == "running"]
            pick = alive[0] if alive else (recs[0] if recs else None)
            if pick and (self._cur is None or self._cur["id"] != pick["id"]):
                self._attach(pick)

    def _attach(self, rec):
        self._cur = rec
        csv = rec.get("frames_csv")
        self._tail = live.FramesTail(csv) if csv else None
        env = _run_env(rec.get("dir", ""))
        pacer = env.get("O2G_PACER", "")
        self._ov = overlay.OverlayModel(enabled=bool(rec.get("enabled")) or rec.get("kind") == "test",
                                        split=env.get("O2G_SPLIT", rec.get("split", "")),
                                        pacer=pacer + (f" {env['O2G_PACER_HZ']} Hz" if pacer == "tick" and env.get("O2G_PACER_HZ") else ""))
        self._ovtail = overlay.FeedTail(csv, self._ov) if csv else None
        self.sampler.interval = 0.5 if rec.get("state") == "running" else 1.0
        self._poll_frames(force=True)

    def _on_run_changed(self, rec):
        if self._cur is None or rec["id"] == self._cur["id"] or rec.get("state") == "running":
            if self._cur is None or rec["id"] != self._cur["id"]:
                self._attach(rec)
            else:
                self._cur = rec
        if rec.get("state") != "running":
            self.sampler.interval = 1.0
            self._poll_frames(force=True)
            g = rec.get("guard_rc")
            if g is not None and g >= 3:
                self.toast.emit(t("toast.guard_rc", rc=g),
                                "error")
            elif rec.get("state") == "refused":
                self.toast.emit(t("toast.not_started", name=rec.get("profile_name"), reason=rec.get("refused") or t("toast.refused")),
                                "error")
            elif rec.get("stopped_by_user"):
                self.toast.emit(t("toast.stopped", name=rec.get("profile_name")), "info")
            else:
                code = rec.get("exit_code")
                self.toast.emit((t("toast.ended", name=rec.get("profile_name")) if code == 0
                                 else t("toast.ended_code", name=rec.get("profile_name"), code=code)),
                                "info" if code == 0 else "error")
        self._load_runs()
        self._load_profiles()
        self._update_live()

    @Slot(str, result="QVariantMap")
    def launch(self, pid):
        p = profiles.get_profile(pid)
        if not p:
            return {"ok": False, "errors": [t("launch.not_saved")]}
        if any(r.get("profile_id") == pid for r in self.runner.active()):
            return {"ok": False, "errors": [t("launch.running")]}
        self._update_gpu_state()
        if self._gpu_state["state"] in ("stop", "down"):
            return {"ok": False, "errors": [self._gpu_state["text"]]}
        pl = launcher.plan(p, self._settings, display_hz=self.display_hz())
        if pl.errors:
            return {"ok": False, "errors": pl.errors}
        try:
            rec = self.runner.start(pl, p)
        except OSError as e:
            return {"ok": False, "errors": [t("launch.could_not_start", reason=e)]}
        self.toast.emit(t("toast.started_hidden" if rec["hidden"] else "toast.started", name=p.name), "info")
        return {"ok": True, "errors": [], "runId": rec["id"]}

    @Slot(result=bool)
    def stopRun(self):
        if any(r.get("state") == "running" for r in self._runs):
            self._load_runs()                              # keeps durations current
        if not self._cur or self._cur.get("state") != "running":
            return False
        return self.runner.stop(self._cur)

    @Slot(str)
    def showRun(self, run_id):
        for r in launcher.list_runs():
            if r["id"] == run_id:
                self._attach(r)
                self._update_live()
                return

    @Slot(str, result=str)
    def runLog(self, run_id):
        d = paths.runs_dir() / run_id
        if not run_id or "/" in run_id or not d.is_dir():
            return ""
        parts = []
        for name in ("argv.txt", "env.txt", "log.txt"):
            f = d / name
            try:
                with open(f, "rb") as fh:
                    fh.seek(0, 2)
                    fh.seek(max(0, fh.tell() - 48000))
                    txt = fh.read().decode(errors="replace")
            except OSError:
                continue
            parts.append(f"── {name}\n{ANSI.sub('', txt).rstrip()}")
        return "\n\n".join(parts)

    @Slot(str, result="QVariantMap")
    def exportReport(self, run_id):
        """Write report.md (Markdown, no personal paths) into the run's folder."""
        from . import report
        d = report.find_run(run_id) if run_id else None
        if d is None:
            return {"ok": False, "error": t("report.no_run")}
        try:
            out = report.export(d)
        except OSError as e:
            return {"ok": False, "error": t("report.write_failed", reason=e.strerror or e)}
        self.toast.emit(t("toast.report_saved"), "info")
        return {"ok": True, "path": str(out), "error": ""}

    @Slot(str)
    def openFolder(self, path):
        p = Path(path)
        if p.is_dir() and (paths.state_dir() in p.parents or paths.config_dir() in p.parents
                           or p in (paths.runs_dir(), paths.profiles_dir())):
            QDesktopServices.openUrl(QUrl.fromLocalFile(str(p)))

    # ---------- live ----------
    def _on_gpu_sample(self, rows):
        self._gpus = rows
        self.gpusChanged.emit()

    def _poll_frames(self, force=False):
        if not self._tail:
            if force:
                self._update_live()
            return
        running = self._cur and self._cur.get("state") == "running"
        if running or force:
            n = self._tail.poll()
            if self._ovtail:
                n += self._ovtail.poll()
            if n or force:
                self._update_live()

    def stop_file(self):
        return launcher.stop_file_for(launcher.guard_for(self._settings))

    def vm_file(self):
        return launcher.vm_file_set(launcher.guard_for(self._settings))

    def _update_gpu_state(self):
        st, text = self.sampler.health()
        new = {"state": st, "text": text}
        if new != self._gpu_state:
            if st in ("stop", "down") and self._gpu_state.get("state") != st:
                self.toast.emit(text, "error")
            elif st == "vm" and self._gpu_state.get("state") != st:
                self.toast.emit(t("toast.gpu1_in_vm"), "info")       # one line; the banners carry the rest
            elif st == "ok" and self._gpu_state.get("state") == "vm":
                self.toast.emit(t("toast.gpu1_back"), "info")        # the marker file is gone: banners go too
            self._gpu_state = new
            self.gpuStateChanged.emit()

    def _slow_tick(self):
        self._update_gpu_state()
        if self._cur and self._cur.get("state") == "running":
            pr = launcher.pacer_from_logs(self._cur["dir"])
            if pr != self._cur.get("pacer_result"):
                self._cur["pacer_result"] = pr
                self._update_live()
        if self._cur and self._cur.get("state") == "running" and self._cur["id"] not in \
                {r["id"] for r in self.runner.active()} and not launcher.alive(self._cur):
            launcher.settle_dead(self._cur)
            self._on_run_changed(self._cur)
            return
        if any(r.get("state") == "running" for r in self._runs):
            self._load_runs()                              # keeps durations current
        if not self._cur or self._cur.get("state") != "running":
            before = {r["id"] for r in self._runs}
            recs = launcher.list_runs(limit=5)
            if any(r["id"] not in before for r in recs):   # a run started elsewhere (CLI)
                self._load_runs(adopt=True)
                self._load_profiles()
        self._update_live()

    def _update_live(self):
        r = self._cur
        st = self._tail.stats() if self._tail else {"has_frames": False, "frames": 0, "fps": 0.0, "avg_ms": 0.0,
                                                   "low1_fps": 0.0, "max_ms": 0.0, "graph": [], "share": []}
        if r:
            started = r.get("started") or 0
            end = r.get("ended") or (time.time() if r.get("state") == "running" else started)
            st["run"] = {"id": r["id"], "name": r.get("profile_name", ""), "state": r.get("state"),
                         "kind": r.get("kind"), "enabled": bool(r.get("enabled")), "split": r.get("split", ""),
                         "hidden": bool(r.get("hidden")), "exit_code": r.get("exit_code"),
                         "guard_rc": r.get("guard_rc"), "pacer_result": r.get("pacer_result") or "",
                         "elapsed": _fmt_dur(end - started), "dir": r.get("dir", ""),
                         "pacer": r.get("pacer_result") or "",
                         "has_csv": bool(r.get("frames_csv"))}
        else:
            st["run"] = {}
        self._live = st
        self._overlay = self._overlay_snapshot()
        self.liveChanged.emit()

    def _overlay_snapshot(self):
        """The overlay panel's data: the run's frame feed plus GPU readings (none while work is stopped)."""
        if self._ov is None:
            return overlay.OverlayModel(enabled=False).snapshot()
        gs = self._gpu_state.get("state")
        if gs == "stop":
            self._ov.set_gpus([], "GPU readings paused: GPU_STOP is set")
        elif gs == "down":
            self._ov.set_gpus([g for g in self._gpus if not g.get("down")], "a GPU does not answer")
        elif gs == "vm":
            self._ov.set_gpus([g for g in self._gpus if g.get("index") == 0], "GPU1 is in a virtual machine")
        else:
            self._ov.set_gpus([g for g in self._gpus if not g.get("paused")])
        snap = self._ov.snapshot()
        running = bool(self._cur and self._cur.get("state") == "running")
        snap["stale"] = not running or self._ovtail is None or self._ovtail.idle_s() > overlay.STALE_S
        snap["running"] = running
        return snap

    def shutdown(self):
        """Stop the GPU sampler and this object's timers. A Backend that is shut down but not yet deleted
        (shiboken6.delete, main.close_window) has no timer left that could fire on a dead object."""
        self.sampler.stop()
        self._frame_timer.stop()
        self._slow_timer.stop()
