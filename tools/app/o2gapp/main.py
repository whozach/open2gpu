# SPDX-License-Identifier: MIT
"""Entry point: the window (single instance) and a small command line.

    open2gpu                     open the window (or bring the open one to the front)
    open2gpu --page live         open on a page: games | live | runs | settings | health | guide
    open2gpu --version           print the app's name and version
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

from . import brand, errors, fileio, launcher, paths, profiles
from .strings import t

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


def _text_scale():
    """OPEN2GPU_TEXT_SCALE: larger text, 1 to 2 (type sizes and control heights; the rest of the layout stays).
    Anything else, or unset: 1. For everything larger, Qt's own QT_SCALE_FACTOR scales the whole window."""
    try:
        v = float(os.environ.get("OPEN2GPU_TEXT_SCALE", "") or 1)
    except ValueError:
        return 1.0
    return v if 1.0 <= v <= 2.0 else 1.0


def cmd_run(a):
    p = profiles.get_profile(a.profile)
    if not p:
        print(t("cli.no_profile_in", profile=a.profile, folder=paths.profiles_dir()), file=sys.stderr)
        return 2
    paths.ensure()
    pl = launcher.plan(p, profiles.load_settings())
    if pl.errors:
        for e in pl.errors:
            print(t("cli.refused", reason=e), file=sys.stderr)
        return 3
    r = launcher.Runner()
    rec = r.start(pl, p)
    print(t("cli.started", run=rec["id"], pid=rec["pid"], folder=rec["dir"]))
    if a.wait:
        while r.active():
            time.sleep(0.2)
        rec = launcher.read_record(rec["dir"])
        print(t("cli.ended", run=rec["id"], state=rec["state"], code=rec["exit_code"]))
        return 0 if rec["exit_code"] == 0 else 1
    return 0


def cmd_list(_a):
    for p in profiles.load_profiles():
        print(t("cli.list_row", id=p.id, kind=p.kind, state=t("cli.on" if p.enabled else "cli.off"), split=p.split,
                name=p.name))
    return 0


def cmd_env(a):
    p = profiles.get_profile(a.profile)
    if not p:
        print(t("cli.no_profile", profile=a.profile), file=sys.stderr)
        return 2
    for k, v in launcher.preview_env(p, profiles.load_settings()).items():
        print(f"{k}={v}")
    return 0


def cmd_report(a):
    from . import report
    d = report.find_run(a.run)
    if d is None:
        print(t("cli.no_run", run=a.run), file=sys.stderr)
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
        print(t("cli.no_profile_see", profile=a.profile, app=brand.APP_ID), file=sys.stderr)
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
        print(t("cli.not_imported"), file=sys.stderr)
        for e in pv["errors"]:
            print(f"  - {e}", file=sys.stderr)
        return 1
    pr = pv["profile"]
    print(t("cli.import_profile_on" if pr["enabled"] else "cli.import_profile_off", name=pr["name"], kind=pr["kind"]))
    print(t("cli.import_runs", runs=pv["runs"]))
    if a.check:
        print(t("cli.check_only"))
        return 0
    mode = "replace" if a.replace else "copy" if a.copy else "new"
    if pv["exists"] and mode == "new":
        print(t("cli.import_exists", name=pv["existing_name"]), file=sys.stderr)
        return 2
    pid, errs = profile_io.import_file(a.file, mode)
    if errs:
        for e in errs:
            print(f"  - {e}", file=sys.stderr)
        return 1
    print(t("cli.import_saved", id=pid))
    return 0


def cmd_diagnostics(a):
    from . import diagnostics
    try:
        out = diagnostics.make(a.out, zip_it=not a.no_zip)
    except diagnostics.Leak as e:
        print(t("cli.diag_not_saved", reason=e), file=sys.stderr)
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
        print(t("cli.no_profile", profile=a.profile), file=sys.stderr)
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
    from PySide6.QtCore import QByteArray
    from PySide6.QtGui import QGuiApplication, QIcon
    from PySide6.QtNetwork import QLocalServer, QLocalSocket

    errors.install()                                            # uncaught errors: logged and shown, never a blank window
    sock_path = paths.local_socket(SOCKET_NAME)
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

    w = build_window(page, select)
    if w["kind"] == "error":                                    # the fallback window: Save diagnostics, Quit
        if not w["engine"].rootObjects():
            close_window(app, w)
            return 1
        app.exec()
        close_window(app, w)
        return 1
    backend, win = w["backend"], w["win"]

    QLocalServer.removeServer(sock_path)
    server = QLocalServer()
    server.setSocketOptions(QLocalServer.SocketOption.UserAccessOption)
    server.listen(sock_path)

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
        errors.set_handler(None)                                # closing: bindings that fail now are not errors
        try:
            w["engine"].warnings.disconnect()
        except (RuntimeError, TypeError):
            pass
        backend.shutdown()
        server.close()
    app.aboutToQuit.connect(on_quit)
    rc = app.exec()
    close_window(app, w)
    import shiboken6
    server.close()
    shiboken6.delete(server)
    return rc


def close_window(app, w):
    """Tear the window down in a fixed order after the event loop ended: window, then engine, then backend.

    Left to Python's last garbage collection, PySide can free a parent before its child and crash after the
    window has closed (seen in the tests with leftover engines). Here every C++ object is deleted while the
    application still exists, so nothing Qt is left for that collection. Safe to call twice."""
    import warnings
    import shiboken6
    from PySide6.QtCore import QEvent
    order = []
    eng = w.get("engine")
    if eng is not None and shiboken6.isValid(eng):
        with warnings.catch_warnings():                         # already disconnected on quit: not an error
            warnings.simplefilter("ignore", RuntimeWarning)
            try:
                eng.warnings.disconnect()
            except (RuntimeError, TypeError):
                pass
        for o in list(eng.rootObjects()):
            if shiboken6.isValid(o):
                shiboken6.delete(o)                             # the window first: its bindings read the backend
                order.append("window")
        app.sendPostedEvents(None, int(QEvent.Type.DeferredDelete.value))
        shiboken6.delete(eng)                                   # then the engine and its QML objects
        order.append("engine")
    b = w.get("backend") or w.get("helper")
    if b is not None and shiboken6.isValid(b):
        if hasattr(b, "shutdown"):
            b.shutdown()                                        # stops the sampler thread (done on quit too)
        shiboken6.delete(b)                                     # the backend last
        order.append("backend")
    w.clear()
    return order


def build_window(page=None, select=None, qml_file=None, backend_factory=None):
    """Build the main window, or the fallback error window when that fails.

    {"kind": "main", engine, backend, win} or {"kind": "error", engine, helper, title, details}.
    Needs a QGuiApplication. Uncaught errors after this show the error panel (qml/ErrorPanel.qml);
    every error is also in errors.log. `qml_file` and `backend_factory` are for tests."""
    import traceback
    from PySide6.QtCore import QUrl
    from PySide6.QtGui import QFontDatabase
    from PySide6.QtQml import QQmlApplicationEngine
    from PySide6.QtGui import QGuiApplication
    from . import errorui, i18n

    i18n.install(QGuiApplication.instance())                    # OPEN2GPU_PSEUDO_LOCALE=1 only
    if not page and not fileio.exists(paths.settings_file()):
        page = "guide"                                          # first run: the setup guide
    try:
        if backend_factory is None:
            from .backend import Backend
            backend_factory = lambda: Backend(reduced_motion=_reduced_motion())  # noqa: E731
        backend = backend_factory()
    except Exception as e:
        details = traceback.format_exc()
        errors.log("start", details)
        sys.stderr.write(details)
        title = t("window.start_failed", error=errors.summary(type(e), e))
        eng, helper = errorui.open_window(title, details)
        return {"kind": "error", "engine": eng, "helper": helper, "title": title, "details": details}

    engine = QQmlApplicationEngine()
    ctx = engine.rootContext()
    ctx.setContextProperty("app", backend)
    ctx.setContextProperty("startPage", page or "")
    ctx.setContextProperty("startSelect", select or "")
    ctx.setContextProperty("monoFamily", QFontDatabase.systemFont(QFontDatabase.SystemFont.FixedFont).family())
    ctx.setContextProperty("windowState", _load_geometry())
    ctx.setContextProperty("textScaleFactor", _text_scale())
    load_warnings, loaded = [], [False]

    def on_warnings(ws):
        for w in ws:
            text = w.toString()
            print("qml:", text, file=sys.stderr)
            if loaded[0]:
                errors.qml_warning(text)
            else:
                load_warnings.append(text)
    engine.warnings.connect(on_warnings)
    engine.load(QUrl.fromLocalFile(str(qml_file or paths.app_root() / "qml" / "Main.qml")))
    if not engine.rootObjects():
        details = "\n".join(load_warnings) or t("window.no_window")
        errors.log("qml-load", details)
        backend.shutdown()
        engine.deleteLater()
        title = t("window.load_failed")
        eng, helper = errorui.open_window(title, details)
        return {"kind": "error", "engine": eng, "helper": helper, "title": title, "details": details}
    loaded[0] = True
    for text in load_warnings:                                  # warnings while loading: logged, not shown
        errors.log("qml", text)
    errors.set_handler(backend.errorRaised.emit)
    return {"kind": "main", "engine": engine, "backend": backend, "win": engine.rootObjects()[0]}


def _geom_file():
    return paths.state_dir() / "window.json"


def _load_geometry():
    try:
        d = json.loads(fileio.read_head(_geom_file(), 64 << 10).decode("utf-8"))
        return {"w": min(16384, max(1040, int(d.get("w", 1180)))), "h": min(16384, max(620, int(d.get("h", 760)))),
                "maximized": bool(d.get("maximized"))}
    except (OSError, ValueError, TypeError, AttributeError, OverflowError, RecursionError):
        return {"w": 1180, "h": 760, "maximized": False}


def _save_geometry(win):
    try:
        from PySide6.QtGui import QWindow
        d = {"w": win.width(), "h": win.height(), "maximized": win.visibility() == QWindow.Visibility.Maximized}
        fileio.atomic_write(_geom_file(), json.dumps(d))
    except Exception:
        pass


def main(argv=None):
    ap = argparse.ArgumentParser(prog=brand.APP_ID, description=f"{brand.NAME}: {brand.TAGLINE}")
    ap.add_argument("--version", action="version", version=f"{brand.NAME} {brand.VERSION}")
    ap.add_argument("--page", choices=("games", "live", "runs", "settings", "health", "guide"))
    ap.add_argument("--select", help=t("cli.h_select"))
    sub = ap.add_subparsers(dest="cmd")
    r = sub.add_parser("run", help=t("cli.h_run"))
    r.add_argument("profile")
    r.add_argument("--wait", action="store_true", help=t("cli.h_wait"))
    sub.add_parser("list", help=t("cli.h_list"))
    e = sub.add_parser("env", help=t("cli.h_env"))
    e.add_argument("profile")
    dr = sub.add_parser("dry-run", help=t("cli.h_dry_run"))
    dr.add_argument("profile")
    dr.add_argument("--json", action="store_true")
    dc = sub.add_parser("doctor", help=t("cli.h_doctor"))
    dc.add_argument("--json", action="store_true")
    ex = sub.add_parser("export", help=t("cli.h_export"))
    ex.add_argument("profile")
    ex.add_argument("-o", "--output", help=t("cli.h_output"))
    im = sub.add_parser("import", help=t("cli.h_import"))
    im.add_argument("file")
    g = im.add_mutually_exclusive_group()
    g.add_argument("--check", action="store_true", help=t("cli.h_check"))
    g.add_argument("--replace", action="store_true", help=t("cli.h_replace"))
    g.add_argument("--copy", action="store_true", help=t("cli.h_copy"))
    dg = sub.add_parser("diagnostics", help=t("cli.h_diagnostics"))
    dg.add_argument("--out", help=t("cli.h_out"))
    dg.add_argument("--no-zip", action="store_true", help=t("cli.h_no_zip"))
    rp = sub.add_parser("report", help=t("cli.h_report"))
    rp.add_argument("run", help=t("cli.h_report_run"))
    rp.add_argument("--stdout", action="store_true", help=t("cli.h_stdout"))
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
