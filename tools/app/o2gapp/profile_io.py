# SPDX-License-Identifier: MIT
"""One game profile as one JSON file: export, and a strict, read-only check before import.

Format (version 1):

    {"format": "open2gpu-profile", "version": 1, "app_version": "0.1.0",
     "profile": {"name": "...", "kind": "wine", "exe": "~/Games/X/x.exe", "split": "2:3", ...}}

`profile` holds the fields of profiles.Profile except `id` (the app picks the file name). Paths under
the home folder are written as `~/...` (the launcher expands `~`), so a file moves between users. The
command line and arguments are kept exactly as written.

Import never starts anything: it reads at most MAX_BYTES of a regular file, rejects anything it does
not know (unknown keys, wrong types, out-of-range values, control characters, relative paths), and
never replaces an existing profile unless the caller says so after asking the user.
"""
import json
import os
import stat
from dataclasses import fields
from pathlib import Path

from . import brand, fileio, profiles
from .strings import t

FORMAT = "open2gpu-profile"
VERSION = 1
MAX_BYTES = 64 * 1024
SUFFIX = ".open2gpu.json"
TOP_KEYS = {"format", "version", "app_version", "profile"}
PATH_FIELDS = ("exe", "workdir", "wine", "prefix")
MAX_LEN = {"name": 80, "hidden_size": 11, "split": 5, "kind": 10, "pacer": 10, "cross": 10}
MAX_LEN_DEFAULT = 4096
FIELDS = {f.name: f for f in fields(profiles.Profile) if f.name != "id"}
DEFAULTS = profiles.Profile()


class ImportError_(ValueError):
    """The file is not a profile this app accepts; .errors lists every reason found."""

    def __init__(self, errors):
        super().__init__("; ".join(errors))
        self.errors = list(errors)


# ---------- export ----------

def _home_to_tilde(p, home):
    if p == home:
        return "~"
    if p.startswith(home.rstrip("/") + "/"):
        return "~/" + p[len(home.rstrip("/")) + 1:]
    return p


def export_dict(p, home=None):
    home = str(home if home is not None else Path.home())
    d = p.to_dict()
    d.pop("id", None)
    for k in PATH_FIELDS:
        d[k] = _home_to_tilde(d[k], home) if d[k] else d[k]
    return {"format": FORMAT, "version": VERSION, "app_version": brand.VERSION, "profile": d}


def export_text(p, home=None):
    return json.dumps(export_dict(p, home), indent=2, ensure_ascii=False) + "\n"


def export_file(p, dest):
    """Write the profile to `dest` (a file path; SUFFIX is added when missing). Returns the path."""
    dest = fileio.expand(dest)
    if not dest.name.endswith(".json"):
        dest = dest.with_name(dest.name + SUFFIX)
    fileio.atomic_write(dest, export_text(p))
    return dest


# ---------- import: read and check ----------

def _no_dupes(pairs):
    keys = [k for k, _ in pairs]
    dup = sorted({k for k in keys if keys.count(k) > 1})
    if dup:
        raise ImportError_([t("import.dup_key", key=_short(dup[0]))])
    return dict(pairs)


def _no_constant(name):
    raise ImportError_([t("import.bad_number", name=name)])


def _short(s, n=40):
    s = str(s)
    s = "".join(c if c.isprintable() else "?" for c in s)
    return s if len(s) <= n else s[:n - 1] + "…"


def read_file(path, limit=MAX_BYTES, too_large="import.too_large_n"):
    """Bytes of a profile file: a regular file of at most `limit` bytes (no device, pipe or folder).
    titles.py reads title profile files through here too, with its own limit and message."""
    p = fileio.expand(path)
    try:
        st = os.stat(p)
    except (OSError, ValueError) as e:
        raise ImportError_([t("import.cannot_read", reason=e.strerror or e)])
    if not stat.S_ISREG(st.st_mode):
        raise ImportError_([t("import.not_file")])
    if st.st_size > limit:
        raise ImportError_([t(too_large, size=st.st_size, kib=limit // 1024)])
    try:
        data = fileio.read_head(p, limit + 1)       # a regular file only, never a wait on a pipe
    except OSError as e:
        raise ImportError_([t("import.cannot_read", reason=e.strerror or e)])
    if len(data) > limit:
        raise ImportError_([t("import.too_large")])
    return data


def parse(data):
    """The profile in `data` (bytes or str) as a checked profiles.Profile without an id.
    Raises ImportError_ with every problem found."""
    if isinstance(data, bytes):
        if len(data) > MAX_BYTES:
            raise ImportError_([t("import.too_large")])
        try:
            data = data.decode("utf-8")
        except UnicodeDecodeError:
            raise ImportError_([t("import.not_utf8")])
    try:
        doc = json.loads(data, object_pairs_hook=_no_dupes, parse_constant=_no_constant)
    except ImportError_:
        raise
    except RecursionError:
        raise ImportError_([t("import.too_deep")])
    except ValueError as e:
        raise ImportError_([t("import.bad_json", error=_short(e, 80))])
    return check(doc)


def check(doc):
    errs = []
    if not isinstance(doc, dict):
        raise ImportError_([t("import.not_object")])
    extra = sorted(set(doc) - TOP_KEYS)
    if extra:
        errs.append(t("import.unknown_top", keys=", ".join(_short(k) for k in extra[:10])))
    if doc.get("format") != FORMAT:
        raise ImportError_(errs + [t("import.bad_format", format=FORMAT)])
    v = doc.get("version")
    if type(v) is not int:
        errs.append(t("import.version_type"))
    elif v > VERSION:
        errs.append(t("import.version_newer", version=v, ours=VERSION))
    elif v < 1:
        errs.append(t("import.version_low"))
    av = doc.get("app_version", "")
    if not isinstance(av, str) or len(av) > 32:
        errs.append(t("import.app_version"))
    raw = doc.get("profile")
    if not isinstance(raw, dict):
        raise ImportError_(errs + [t("import.profile_object")])

    unknown = sorted(set(raw) - set(FIELDS))
    if unknown:
        keys = ", ".join(_short(k) for k in unknown[:10])
        errs.append(t("import.unknown_keys_more", keys=keys, more=len(unknown) - 10) if len(unknown) > 10
                    else t("import.unknown_keys", keys=keys))
    p = profiles.Profile()
    for k, v in raw.items():
        if k not in FIELDS:
            continue
        want = type(getattr(DEFAULTS, k))
        if type(v) is not want:                      # exact: true is not 1, 1.0 is not 1, "1" is not 1
            errs.append(t("import.wrong_type", key=k, want=_type_name(want), got=_type_name(type(v))))
            continue
        if want is str:
            lim = MAX_LEN.get(k, MAX_LEN_DEFAULT)
            if len(v) > lim:
                errs.append(t("import.too_long", key=k, limit=lim))
                continue
            if any(ord(c) < 32 or ord(c) == 127 for c in v):
                errs.append(t("import.control_chars", key=k))
                continue
            if k in PATH_FIELDS and v and not (v.startswith("/") or v == "~" or v.startswith("~/")):
                errs.append(t("import.not_full_path", key=k, value=_short(v)))
                continue
        if want is int and not -10**9 <= v <= 10**9:
            errs.append(t("import.out_of_range", key=k))
            continue
        setattr(p, k, v)
    errs += [msg for _, msg in profiles.problems(p)]
    if errs:
        raise ImportError_(errs)
    return p


TYPE_NAMES = {bool: "import.type_bool", int: "import.type_int", str: "import.type_str", float: "import.type_float",
              list: "import.type_list", dict: "import.type_dict", type(None): "import.type_null"}


def _type_name(typ):
    return t(TYPE_NAMES[typ]) if typ in TYPE_NAMES else typ.__name__


# ---------- import: preview and save ----------

def preview(path):
    """What importing `path` would do, without writing anything:
    {ok, errors, profile (dict), id, exists, existing_name, runs}."""
    try:
        p = parse(read_file(path))
    except ImportError_ as e:
        return {"ok": False, "errors": e.errors, "profile": {}, "id": "", "exists": False,
                "existing_name": "", "runs": ""}
    pid = profiles.slug(p.name)
    cur = profiles.get_profile(pid)
    if p.kind == "wine":
        runs = p.exe + (" " + p.args if p.args else "")
    elif p.kind == "native":
        runs = p.command + (" " + p.args if p.args else "")
    else:
        runs = t("import.runs_smoke")
    return {"ok": True, "errors": [], "profile": p.to_dict(), "id": pid, "exists": cur is not None,
            "existing_name": cur.name if cur else "", "runs": runs}


def import_file(path, mode="new"):
    """Save the profile in `path`. mode: "new" (refuses when a profile with that id exists),
    "replace" (overwrite it; only after the user confirmed) or "copy" (keep both, new id).
    Returns (profile_id, errors). Nothing is started."""
    if mode not in ("new", "replace", "copy"):
        return "", [t("import.bad_mode", mode=repr(mode))]
    try:
        p = parse(read_file(path))
    except ImportError_ as e:
        return "", e.errors
    existing = {q.id for q in profiles.load_profiles()}
    pid = profiles.slug(p.name)
    if pid in existing:
        if mode == "new":
            return "", [t("import.exists", name=profiles.get_profile(pid).name)]
        if mode == "copy":
            pid = profiles.unique_id(p.name, existing)
    p.id = pid
    errs = profiles.save_profile(p)
    return (p.id, []) if not errs else ("", errs)
