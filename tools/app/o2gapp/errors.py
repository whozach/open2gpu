# SPDX-License-Identifier: MIT
"""The app's error log and the hooks that catch uncaught errors.

Every uncaught Python error (main thread, Qt slot called from QML, or a worker thread) is written to
$XDG_STATE_HOME/open2gpu/errors.log with a time stamp and handed to a callback, which shows the error
panel in the window (or the fallback error window when the main window could not load). The log is
capped (LOG_MAX bytes; the older half is dropped) and goes into the diagnostics bundle, redacted.
"""
import re
import stat
import sys
import threading
import time
import traceback

from . import fileio, paths

LOG_MAX = 256 * 1024
_handler = None                 # callback(title, details) once the window can show errors
_pending = []                   # errors that came before a handler was set
_last_py = (0.0, "")            # (monotonic time, message) of the last Python error
# A QML warning that is a JavaScript error (a binding or handler threw). Other warnings are logged only.
JS_ERROR_RX = re.compile(r"\b(?:TypeError|ReferenceError|RangeError|SyntaxError|URIError|EvalError|Error): ")
WHERE_RX = re.compile(r"^(?:file://)?(?P<file>[^\s]*?\.qml):(?P<line>\d+)(?::\d+)?: ")
SAME_ERROR_S = 2.0              # a Python slot error comes back as a QML "Error:"; shown once


def log_file():
    return paths.state_dir() / "errors.log"


def log(kind, details):
    f = log_file()
    try:
        f.parent.mkdir(parents=True, exist_ok=True)
        st = fileio.stat_of(f)
        if st and not stat.S_ISREG(st.st_mode):
            return              # not a file (a pipe, a folder): writing could wait for ever; the log is skipped
        if st and st.st_size > LOG_MAX:
            data = fileio.read_tail(f, LOG_MAX // 2)
            cut = data.find(b"\n=== ")
            f.write_bytes(data[cut + 1:] if cut >= 0 else data)
        with open(f, "a", encoding="utf-8") as out:
            out.write(f"=== {time.strftime('%Y-%m-%d %H:%M:%S')} {kind}\n{details.rstrip()}\n")
    except OSError:
        pass                    # the log must never raise


def tail(lines=200):
    try:
        text = fileio.read_tail(log_file(), LOG_MAX).decode("utf-8", "replace")
        return "\n".join(text.splitlines()[-lines:])
    except OSError:
        return ""


def summary(exc_type, exc):
    """A one-line, plain description of an error."""
    name = getattr(exc_type, "__name__", str(exc_type))
    msg = str(exc).strip().splitlines()[0] if str(exc).strip() else ""
    return f"{name}: {msg}" if msg else name


def report(kind, title, details):
    """Log an error and show it (or keep it until the window can show it)."""
    log(kind, details)
    if _handler is not None:
        try:
            _handler(title, details)
        except Exception:
            pass
    else:
        _pending.append((title, details))


def set_handler(fn):
    """fn(title, details) shows an error; errors that came earlier are shown now."""
    global _handler
    _handler = fn
    while _pending and fn is not None:
        t, d = _pending.pop(0)
        try:
            fn(t, d)
        except Exception:
            pass


def pending():
    return list(_pending)


def qml_warning(text):
    """A QML warning after the window loaded: JavaScript errors are shown, others only logged."""
    if not JS_ERROR_RX.search(text):
        log("qml-warning", text)
        return
    t, msg = _last_py
    if msg and time.monotonic() - t < SAME_ERROR_S and text.rstrip().endswith(msg):
        log("qml", text)                         # the Python error behind it is already shown
        return
    m = WHERE_RX.match(text)
    body = text[m.end():] if m else text
    where = f" ({m.group('file').rsplit('/', 1)[-1]}:{m.group('line')})" if m else ""
    report("qml", body.strip().splitlines()[0] + where, text)


def _remember_py(exc):
    global _last_py
    _last_py = (time.monotonic(), str(exc).strip())


def _excepthook(exc_type, exc, tb):
    if issubclass(exc_type, KeyboardInterrupt):
        sys.__excepthook__(exc_type, exc, tb)
        return
    _remember_py(exc)
    details = "".join(traceback.format_exception(exc_type, exc, tb))
    sys.stderr.write(details)
    report("python", summary(exc_type, exc), details)


def _thread_hook(args):
    if args.exc_type is SystemExit:
        return
    _remember_py(args.exc_value)
    details = f"in thread {getattr(args.thread, 'name', '?')}\n" + \
        "".join(traceback.format_exception(args.exc_type, args.exc_value, args.exc_traceback))
    sys.stderr.write(details)
    report("thread", summary(args.exc_type, args.exc_value), details)


def install():
    """Catch uncaught errors from here on (main thread, Qt slots, worker threads)."""
    sys.excepthook = _excepthook
    threading.excepthook = _thread_hook


def uninstall():
    global _handler, _last_py
    _last_py = (0.0, "")
    sys.excepthook = sys.__excepthook__
    threading.excepthook = threading.__excepthook__
    _handler = None
    _pending.clear()
