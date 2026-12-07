"""Entry point: the window (single instance) and a small command line.

    open2gpu                     open the window (or bring the open one to the front)
    open2gpu --page live         open on a page: games | live | runs | settings | health | guide
    open2gpu run <profile-id>    start a profile without the window; the window shows it if open
    open2gpu list                list profiles
    open2gpu env <profile-id>    print the variables a launch would set
    open2gpu dry-run <profile-id> [--json]
                                 the exact command, run.sh, game.sh and variables; starts nothing
    open2gpu report <run> [--stdout]
                                 a shareable Markdown report of one run (no personal paths)
    open2gpu doctor [--json]     health check of this machine (read-only; exit 1 = something to fix)
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time

from . import brand, launcher, paths, profiles

SOCKET_NAME = f"{brand.APP_ID}.sock"


def _reduced_motion():
    if os.environ.get("OPEN2GPU_REDUCED_MOTION", "") not in ("", "0"):
        return True
    gs = shutil.which("gsettings")
    if gs:
        try:
            out = subprocess.run([gs, "get", "org.gnome.desktop.interface", "enable-animations"],
                                 capture_output=True, text=True, timeout=1).stdout.strip()
            return out == "false"
        except (OSError, subprocess.TimeoutExpired):
            pass
    return False


def cmd_run(a):
    p = profiles.get_profile(a.profile)
    if not p:
        print(f"no profile '{a.profile}' in {paths.profiles_dir()}", file=sys.stderr)
        return 2
    paths.ensure()
    pl = launcher.plan(p, profiles.load_settings())
    if pl.errors:
        for e in pl.errors:
            print("refused:", e, file=sys.stderr)
        return 3
    r = launcher.Runner()
    rec = r.start(pl, p)
    print(f"run {rec['id']} started (pid {rec['pid']}), folder {rec['dir']}")
    if a.wait:
        while r.active():
            time.sleep(0.2)
        rec = launcher.read_record(rec["dir"])
        print(f"run {rec['id']} {rec['state']}, exit code {rec['exit_code']}")
        return 0 if rec["exit_code"] == 0 else 1
    return 0


def cmd_list(_a):
    for p in profiles.load_profiles():
        print(f"{p.id:24} {p.kind:7} {'on ' if p.enabled else 'off'} split {p.split}  {p.name}")
    return 0


def cmd_env(a):
    p = profiles.get_profile(a.profile)
    if not p:
        print(f"no profile '{a.profile}'", file=sys.stderr)
        return 2
    for k, v in launcher.preview_env(p, profiles.load_settings()).items():
        print(f"{k}={v}")
    return 0


def cmd_report(a):
    from . import report
    d = report.find_run(a.run)
    if d is None:
        print(f"no run '{a.run}'", file=sys.stderr)
        return 2
    if a.stdout:
        sys.stdout.write(report.build(d))
    else:
        print(report.export(d))
    return 0


def cmd_export(a):
    from . import profile_io
    p = profiles.get_profile(a.profile)
    if p is None:
        print(f"no profile '{a.profile}' (see: {brand.APP_ID} list)", file=sys.stderr)
        return 2
    if a.output in (None, "-"):
        sys.stdout.write(profile_io.export_text(p))
    else:
        print(profile_io.export_file(p, a.output))
    return 0


def cmd_import(a):
    """Check (and with --replace/--copy or no clash, save) a profile file. Never starts anything."""
    from . import profile_io
    pv = profile_io.preview(a.file)
    if not pv["ok"]:
        print("not imported:", file=sys.stderr)
        for e in pv["errors"]:
            print(f"  - {e}", file=sys.stderr)
        return 1
    print(f"profile: {pv['profile']['name']} ({pv['profile']['kind']}, Open2GPU "
          f"{'on' if pv['profile']['enabled'] else 'off'})")
    print(f"runs:    {pv['runs']}")
    if a.check:
        print("check only: nothing saved")
        return 0
    mode = "replace" if a.replace else "copy" if a.copy else "new"
    if pv["exists"] and mode == "new":
        print(f"a profile named \"{pv['existing_name']}\" exists: add --replace to overwrite it or "
              "--copy to keep both", file=sys.stderr)
        return 2
    pid, errs = profile_io.import_file(a.file, mode)
    if errs:
        for e in errs:
            print(f"  - {e}", file=sys.stderr)
        return 1
    print(f"saved as {pid} (nothing was started)")
    return 0


def cmd_diagnostics(a):
    from . import diagnostics
    try:
        out = diagnostics.make(a.out, zip_it=not a.no_zip)
    except diagnostics.Leak as e:
        print(f"not saved: {e}", file=sys.stderr)
        return 1
    print(out)
    return 0


def cmd_doctor(a):
    from . import doctor
    rows = doctor.run()
    if a.json:
        state, text = doctor.summary(rows)
        print(json.dumps({"state": state, "summary": text, "checks": rows}, indent=2))
    else:
        sys.stdout.write(doctor.text(rows))
    return 1 if doctor.summary(rows)[0] == "error" else 0


def cmd_dry_run(a):
    p = profiles.get_profile(a.profile)
    if not p:
        print(f"no profile '{a.profile}'", file=sys.stderr)
        return 2
    d = launcher.dry_run(p, profiles.load_settings())
    if a.json:
        print(json.dumps(d, indent=2))
    else:
        sys.stdout.write(launcher.dry_run_text(d))
    return 0 if d["ok"] else 1


def run_window(page=None, select=None):
    os.environ.setdefault("QT_QUICK_BACKEND", "software")     # CPU drawing: no GPU time, no driver load
    os.environ.setdefault("QT_QUICK_CONTROLS_STYLE", "Basic")
    from PySide6.QtCore import QUrl, QByteArray
    from PySide6.QtGui import QGuiApplication, QIcon, QFontDatabase
    from PySide6.QtNetwork import QLocalServer, QLocalSocket
    from PySide6.QtQml import QQmlApplicationEngine

    sock_path = str(paths.runtime_dir() / SOCKET_NAME)
    msg = json.dumps({"page": page or "", "select": select or ""}).encode()
    probe = QLocalSocket()
    probe.connectToServer(sock_path)
    if probe.waitForConnected(300):                            # already open: hand over and exit
        probe.write(QByteArray(msg))
        probe.waitForBytesWritten(300)
        probe.disconnectFromServer()
        return 0

    app = QGuiApplication(sys.argv)
    app.setApplicationName(brand.NAME)
    app.setApplicationDisplayName(brand.NAME)
    app.setOrganizationName(brand.APP_ID)
    app.setDesktopFileName(brand.APP_ID)
    icon_path = paths.app_root() / "packaging" / f"{brand.APP_ID}.svg"
    app.setWindowIcon(QIcon(str(icon_path)))

    if not page and not paths.settings_file().exists():
        page = "guide"                                          # first run: the setup guide
    from .backend import Backend
    backend = Backend(reduced_motion=_reduced_motion())

    QLocalServer.removeServer(sock_path)
    server = QLocalServer()
    server.setSocketOptions(QLocalServer.SocketOption.UserAccessOption)
    server.listen(sock_path)

    engine = QQmlApplicationEngine()
    engine.rootContext().setContextProperty("app", backend)
    engine.rootContext().setContextProperty("startPage", page or "")
    engine.rootContext().setContextProperty("startSelect", select or "")
    engine.rootContext().setContextProperty("monoFamily",
                                            QFontDatabase.systemFont(QFontDatabase.SystemFont.FixedFont).family())
    engine.rootContext().setContextProperty("windowState", _load_geometry())
    engine.warnings.connect(lambda ws: [print("qml:", w.toString(), file=sys.stderr) for w in ws])
    engine.load(QUrl.fromLocalFile(str(paths.app_root() / "qml" / "Main.qml")))
    if not engine.rootObjects():
        return 1
    win = engine.rootObjects()[0]

    def on_conn():
        c = server.nextPendingConnection()
        def read():
            try:
                d = json.loads(bytes(c.readAll()).decode() or "{}")
            except ValueError:
                d = {}
            if d.get("page"):
                backend.pageRequested.emit(d["page"])
            if d.get("select"):
                backend.selectRequested.emit(d["select"])
            win.show()
            win.raise_()
            win.requestActivate()
        c.readyRead.connect(read)
        c.disconnected.connect(c.deleteLater)
    server.newConnection.connect(on_conn)

    def on_quit():
        _save_geometry(win)
        backend.shutdown()
        server.close()
    app.aboutToQuit.connect(on_quit)
    return app.exec()


def _geom_file():
    return paths.state_dir() / "window.json"


def _load_geometry():
    try:
        d = json.loads(_geom_file().read_text())
        return {"w": max(1040, int(d.get("w", 1180))), "h": max(620, int(d.get("h", 760))),
                "maximized": bool(d.get("maximized"))}
    except (OSError, ValueError, TypeError):
        return {"w": 1180, "h": 760, "maximized": False}


def _save_geometry(win):
    try:
        from PySide6.QtGui import QWindow
        d = {"w": win.width(), "h": win.height(), "maximized": win.visibility() == QWindow.Visibility.Maximized}
        _geom_file().parent.mkdir(parents=True, exist_ok=True)
        _geom_file().write_text(json.dumps(d))
    except Exception:
        pass


def main(argv=None):
    ap = argparse.ArgumentParser(prog=brand.APP_ID, description=f"{brand.NAME}: {brand.TAGLINE}")
    ap.add_argument("--page", choices=("games", "live", "runs", "settings", "health", "guide"))
    ap.add_argument("--select", help="profile id to select on the Games page")
    sub = ap.add_subparsers(dest="cmd")
    r = sub.add_parser("run", help="start a profile without the window")
    r.add_argument("profile")
    r.add_argument("--wait", action="store_true", help="wait for the run to end and return its result")
    sub.add_parser("list", help="list profiles")
    e = sub.add_parser("env", help="print the variables a launch would set")
    e.add_argument("profile")
    dr = sub.add_parser("dry-run", help="show the exact command, scripts and variables of a launch; starts nothing")
    dr.add_argument("profile")
    dr.add_argument("--json", action="store_true")
    dc = sub.add_parser("doctor", help="health check: is this machine ready? (read-only, no GPU call)")
    dc.add_argument("--json", action="store_true")
    ex = sub.add_parser("export", help="write a profile as one JSON file (stdout, or -o FILE)")
    ex.add_argument("profile")
    ex.add_argument("-o", "--output", help="file to write (adds .open2gpu.json when it has no .json)")
    im = sub.add_parser("import", help="check a profile file and save it; never starts anything")
    im.add_argument("file")
    g = im.add_mutually_exclusive_group()
    g.add_argument("--check", action="store_true", help="only check the file; save nothing")
    g.add_argument("--replace", action="store_true", help="overwrite a profile with the same name")
    g.add_argument("--copy", action="store_true", help="keep both when a profile with the same name exists")
    dg = sub.add_parser("diagnostics", help="save a redacted diagnostics bundle (folder + zip) to attach to an issue")
    dg.add_argument("--out", help="folder to put the bundle in (default: the app's state folder)")
    dg.add_argument("--no-zip", action="store_true", help="keep only the folder")
    rp = sub.add_parser("report", help="write report.md (Markdown, no personal paths) into a run folder")
    rp.add_argument("run", help="run id (see the Runs page) or run folder")
    rp.add_argument("--stdout", action="store_true", help="print the report instead of writing it")
    a = ap.parse_args(argv)
    if a.cmd == "report":
        return cmd_report(a)
    if a.cmd == "diagnostics":
        return cmd_diagnostics(a)
    if a.cmd == "export":
        return cmd_export(a)
    if a.cmd == "import":
        return cmd_import(a)
    if a.cmd == "doctor":
        return cmd_doctor(a)
    if a.cmd == "dry-run":
        return cmd_dry_run(a)
    if a.cmd == "run":
        return cmd_run(a)
    if a.cmd == "list":
        return cmd_list(a)
    if a.cmd == "env":
        return cmd_env(a)
    return run_window(a.page, a.select)
