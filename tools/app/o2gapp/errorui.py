# SPDX-License-Identifier: MIT
"""The fallback error window (qml/ErrorWindow.qml): shown when the main window could not be built.

It needs only Qt and this module, not the Backend (which may be what failed). Save diagnostics works
here too: the bundle reads files only, and each of its parts is made on its own.
"""
from pathlib import Path

from PySide6.QtCore import QObject, QUrl, Slot
from PySide6.QtGui import QDesktopServices, QGuiApplication

from . import paths


class ErrorHelper(QObject):
    @Slot(result="QVariantMap")
    def saveDiagnostics(self):
        from . import diagnostics
        try:
            z = diagnostics.make()
        except diagnostics.Leak as e:
            return {"ok": False, "path": "", "folder": "", "name": "", "error": str(e)}
        except Exception as e:                      # this window must stay usable whatever fails
            return {"ok": False, "path": "", "folder": "", "name": "", "error": f"{e.__class__.__name__}: {e}"}
        return {"ok": True, "path": str(z), "folder": str(z.parent), "name": z.name, "error": ""}

    @Slot(str)
    def copyText(self, text):
        QGuiApplication.clipboard().setText(text)

    @Slot(str)
    def openFolder(self, folder):
        if folder and Path(folder).is_dir():
            QDesktopServices.openUrl(QUrl.fromLocalFile(folder))


def open_window(title, details):
    """Load the fallback window; returns (engine, helper), which the caller keeps alive."""
    from PySide6.QtQml import QQmlApplicationEngine
    helper = ErrorHelper()
    eng = QQmlApplicationEngine()
    eng.rootContext().setContextProperty("helper", helper)
    eng.rootContext().setContextProperty("failure", {"title": title, "details": details})
    eng.load(QUrl.fromLocalFile(str(paths.app_root() / "qml" / "ErrorWindow.qml")))
    return eng, helper
