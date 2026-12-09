# SPDX-License-Identifier: MIT
"""Run the app tests with one chosen font family and no other, to see the layout as another machine would.

    O2G_TEST_FONT="Liberation Sans" python3 -m test.run

The family's files are looked up with fc-list (fontconfig), linked into a private folder, and FONTCONFIG_FILE
points Qt at a fontconfig file that lists only that folder (with its own cache in the same place). Every text
the app draws then uses that family, whatever it asks for (Theme.font is "Inter"; a missing family falls back
to the only one there). Without O2G_TEST_FONT nothing changes: the machine's own fonts are used, as on CI.
install() must run before Qt is loaded; test/__init__.py calls it.
"""
import atexit
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

ENV = "O2G_TEST_FONT"


class FontMissing(RuntimeError):
    pass


def files_of(family):
    """The font files of `family` on this machine (fc-list), or []."""
    try:
        out = subprocess.run(["fc-list", f":family={family}", "file"], capture_output=True, text=True,
                             timeout=20).stdout
    except (OSError, subprocess.SubprocessError):
        return []
    return sorted({line.split(":")[0].strip() for line in out.splitlines() if line.strip()})


def conf_text(font_dir, cache_dir):
    return ("<?xml version=\"1.0\"?>\n<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n<fontconfig>\n"
            f"  <dir>{font_dir}</dir>\n  <cachedir>{cache_dir}</cachedir>\n</fontconfig>\n")


def install(family=None):
    """Pin Qt to `family` (default: $O2G_TEST_FONT). Returns the family, or None when nothing is pinned.
    Raises FontMissing when the family has no files here (a typo would otherwise test the usual fonts)."""
    family = family if family is not None else os.environ.get(ENV, "").strip()
    if not family:
        return None
    files = files_of(family)
    if not files:
        raise FontMissing(f"{ENV}={family!r}: no such font family here (fc-list :family=... finds no file)")
    root = Path(tempfile.mkdtemp(prefix="o2g-font-"))
    atexit.register(shutil.rmtree, root, True)
    (root / "fonts").mkdir()
    (root / "cache").mkdir()
    for i, f in enumerate(files):
        (root / "fonts" / f"{i}-{Path(f).name}").symlink_to(f)
    conf = root / "fonts.conf"
    conf.write_text(conf_text(root / "fonts", root / "cache"), encoding="utf-8")
    os.environ["FONTCONFIG_FILE"] = str(conf)
    os.environ.pop("FONTCONFIG_PATH", None)
    return family
