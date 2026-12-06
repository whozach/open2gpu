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

from . import brand, profiles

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
    dest = Path(dest).expanduser()
    if not dest.name.endswith(".json"):
        dest = dest.with_name(dest.name + SUFFIX)
    tmp = dest.with_name(dest.name + ".tmp")
    tmp.write_text(export_text(p))
    os.replace(tmp, dest)
    return dest


# ---------- import: read and check ----------

def _no_dupes(pairs):
    keys = [k for k, _ in pairs]
    dup = sorted({k for k in keys if keys.count(k) > 1})
    if dup:
        raise ImportError_([f"Key given twice: {_short(dup[0])}."])
    return dict(pairs)


def _no_constant(name):
    raise ImportError_([f"{name} is not a number this app accepts."])


def _short(s, n=40):
    s = str(s)
    s = "".join(c if c.isprintable() else "?" for c in s)
    return s if len(s) <= n else s[:n - 1] + "…"


def read_file(path):
    """Bytes of a profile file: a regular file of at most MAX_BYTES (no device, pipe or folder)."""
    p = Path(path).expanduser()
    try:
        st = os.stat(p)
    except OSError as e:
        raise ImportError_([f"Cannot read the file: {e.strerror or e}."])
    if not stat.S_ISREG(st.st_mode):
        raise ImportError_(["Not a regular file."])
    if st.st_size > MAX_BYTES:
        raise ImportError_([f"File is too large ({st.st_size} bytes; a profile is under {MAX_BYTES // 1024} KiB)."])
    with open(p, "rb") as f:
        data = f.read(MAX_BYTES + 1)
    if len(data) > MAX_BYTES:
        raise ImportError_(["File is too large."])
    return data


def parse(data):
    """The profile in `data` (bytes or str) as a checked profiles.Profile without an id.
    Raises ImportError_ with every problem found."""
    if isinstance(data, bytes):
        if len(data) > MAX_BYTES:
            raise ImportError_(["File is too large."])
        try:
            data = data.decode("utf-8")
        except UnicodeDecodeError:
            raise ImportError_(["Not UTF-8 text."])
    try:
        doc = json.loads(data, object_pairs_hook=_no_dupes, parse_constant=_no_constant)
    except ImportError_:
        raise
    except RecursionError:
        raise ImportError_(["Nested too deeply."])
    except ValueError as e:
        raise ImportError_([f"Not valid JSON ({_short(e, 80)})."])
    return check(doc)


def check(doc):
    errs = []
    if not isinstance(doc, dict):
        raise ImportError_(["Not an Open2GPU profile file (expected a JSON object)."])
    extra = sorted(set(doc) - TOP_KEYS)
    if extra:
        errs.append("Unknown top-level keys: " + ", ".join(_short(k) for k in extra[:10]) + ".")
    if doc.get("format") != FORMAT:
        raise ImportError_(errs + [f'Not an Open2GPU profile file ("format" must be "{FORMAT}").'])
    v = doc.get("version")
    if type(v) is not int:
        errs.append('"version" must be a whole number.')
    elif v > VERSION:
        errs.append(f"Made by a newer Open2GPU (format version {v}); this app reads version {VERSION}.")
    elif v < 1:
        errs.append('"version" must be 1 or more.')
    av = doc.get("app_version", "")
    if not isinstance(av, str) or len(av) > 32:
        errs.append('"app_version" must be a short text.')
    raw = doc.get("profile")
    if not isinstance(raw, dict):
        raise ImportError_(errs + ['"profile" must be a JSON object.'])

    unknown = sorted(set(raw) - set(FIELDS))
    if unknown:
        errs.append("Unknown profile keys: " + ", ".join(_short(k) for k in unknown[:10])
                    + (f" and {len(unknown) - 10} more" if len(unknown) > 10 else "") + ".")
    p = profiles.Profile()
    for k, v in raw.items():
        if k not in FIELDS:
            continue
        want = type(getattr(DEFAULTS, k))
        if type(v) is not want:                      # exact: true is not 1, 1.0 is not 1, "1" is not 1
            errs.append(f'"{k}" must be {_type_name(want)}, not {_type_name(type(v))}.')
            continue
        if want is str:
            lim = MAX_LEN.get(k, MAX_LEN_DEFAULT)
            if len(v) > lim:
                errs.append(f'"{k}" is too long (over {lim} characters).')
                continue
            if any(ord(c) < 32 or ord(c) == 127 for c in v):
                errs.append(f'"{k}" contains control characters (such as a line break).')
                continue
            if k in PATH_FIELDS and v and not (v.startswith("/") or v == "~" or v.startswith("~/")):
                errs.append(f'"{k}" must be a full path (starting with / or ~/), not "{_short(v)}".')
                continue
        if want is int and not -10**9 <= v <= 10**9:
            errs.append(f'"{k}" is out of range.')
            continue
        setattr(p, k, v)
    errs += [msg for _, msg in profiles.problems(p)]
    if errs:
        raise ImportError_(errs)
    return p


def _type_name(t):
    return {bool: "true or false", int: "a whole number", str: "text", float: "a decimal number",
            list: "a list", dict: "an object", type(None): "null"}.get(t, t.__name__)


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
        runs = "the built-in smoke test"
    return {"ok": True, "errors": [], "profile": p.to_dict(), "id": pid, "exists": cur is not None,
            "existing_name": cur.name if cur else "", "runs": runs}


def import_file(path, mode="new"):
    """Save the profile in `path`. mode: "new" (refuses when a profile with that id exists),
    "replace" (overwrite it; only after the user confirmed) or "copy" (keep both, new id).
    Returns (profile_id, errors). Nothing is started."""
    if mode not in ("new", "replace", "copy"):
        return "", [f"Unknown import mode {mode!r}."]
    try:
        p = parse(read_file(path))
    except ImportError_ as e:
        return "", e.errors
    existing = {q.id for q in profiles.load_profiles()}
    pid = profiles.slug(p.name)
    if pid in existing:
        if mode == "new":
            return "", [f'A profile named "{profiles.get_profile(pid).name}" exists. Replace it or keep both.']
        if mode == "copy":
            pid = profiles.unique_id(p.name, existing)
    p.id = pid
    errs = profiles.save_profile(p)
    return (p.id, []) if not errs else ("", errs)
