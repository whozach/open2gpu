# SPDX-License-Identifier: MIT
"""Translations of the window's text.

Every user-visible QML string goes through qsTr() (test/test_i18n.py finds any that does not). No translation
ships yet. OPEN2GPU_PSEUDO_LOCALE=1 turns on a pseudo-locale instead: every string is wrapped in [[ ]], made
about 30 % longer and given accented vowels. Text that cannot be translated then shows up unwrapped, and text
that a longer language would cut or push out of place shows up cut. The app's Python messages (strings.t) get
the same treatment, so the window's whole text is covered. Placeholders (%1, %L1, %n, {field}) are kept.
"""
import math
import os

PAD = 0.30
_ACCENT = str.maketrans("aeiouAEIOU", "áéíóúÁÉÍÓÚ")
_installed = None


def enabled():
    return os.environ.get("OPEN2GPU_PSEUDO_LOCALE", "") not in ("", "0")


def pseudo(s, braces=False):
    """`s` in the pseudo-locale: "[[" + s with accented vowels + "~" for 30 % of its length + "]]".
    Qt placeholders (%1..%99, %L1, %n) stay as they are; with braces=True so do Python {fields}."""
    if not s or s.startswith("[["):
        return s
    out, i, n = [], 0, len(s)
    while i < n:
        c = s[i]
        if c == "%" and i + 1 < n:
            j = i + 1
            if s[j] == "L":
                j += 1
            k = j
            while k < n and s[k].isdigit():
                k += 1
            if k == j and k < n and s[k] == "n":
                k += 1
            if k > j:
                out.append(s[i:k])
                i = k
                continue
        if braces and c == "{":
            k = s.find("}", i)
            if k > i:
                out.append(s[i:k + 1])
                i = k + 1
                continue
        out.append(c.translate(_ACCENT))
        i += 1
    return "[[" + "".join(out) + "~" * max(1, math.ceil(len(s) * PAD)) + "]]"


def install(app):
    """With OPEN2GPU_PSEUDO_LOCALE set: put the pseudo-locale translator on `app` (a QGuiApplication) and
    wrap strings.t too. Once per process; returns the translator, or None when the variable is not set."""
    global _installed
    if not enabled():
        return None
    if _installed is not None:
        return _installed
    from PySide6.QtCore import QTranslator
    from . import strings

    class Pseudo(QTranslator):
        def translate(self, context, source, disambiguation=None, n=-1):
            return pseudo(source)

        def isEmpty(self):
            return False

    tr = Pseudo(app)
    app.installTranslator(tr)
    strings.set_pseudo(lambda s: pseudo(s, braces=True))
    _installed = tr
    return tr
