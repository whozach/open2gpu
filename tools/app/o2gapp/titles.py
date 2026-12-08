# SPDX-License-Identifier: MIT
"""Title profiles: the render build's per-game list (AFR allowed, refused or untested; copy budget; rules;
the detection run each entry comes from). Format version 1 belongs to the render core: docs/title-profiles.md
(core/profile/title_profile.cpp is the reference loader). This module reads it with the same rules, so a file
the render build rejects is rejected here too, and the reverse; core/profile/cases/ holds the shared cases.

The app keeps the user's copy (title-profiles.json in its settings folder) and only reads it: it shows the
list, shows a game's entries in the editor, and passes the file's path to a two-GPU launch in
O2G_TITLE_PROFILES (never values from it). The render build decides: it splits a title only when its entry
says "allowed". "refused" is a decision, not a launch refusal: the game still starts, on one GPU; the app shows
the reason and offers no override. Import checks a file and replaces the copy only when asked; nothing starts.
"""
import json
import re
from pathlib import Path

from . import fileio, paths, profile_io
from .profile_io import ImportError_, _short
from .strings import t

FORMAT = "open2gpu-title-profiles"
VERSION = 1
MAX_BYTES = 1 << 20                 # 1 MiB
MAX_ITEMS = 2048                    # titles, and any other list
MAX_DEPTH = 8                       # JSON nesting
MAX_KEYS = 64                       # keys in one object
MAX_NUMBER_CHARS = 32
MAX_BUDGET = 4096
MIN_DETECT_FRAMES = 100
DETECTOR = "step-f-v1"
MAX_ERRORS = 20
FILE_NAME = "title-profiles.json"
SUFFIX = ".title-profiles.json"
ENV = "O2G_TITLE_PROFILES"

APIS = ("d3d9", "d3d10", "d3d11", "d3d12", "vulkan", "opengl")
AFR = ("allowed", "refused", "untested")
ACTIONS = ("copy", "recompute", "refuse")
CLASSES = ("render-target", "depth-stencil", "uav-texture", "uav-buffer", "stream-out", "texture", "buffer", "other")
WRITE_CLASSES = ("constant", "vertex-index", "texture", "persistent")
TOP_KEYS = ("format", "version", "titles")
TITLE_KEYS = ("id", "name", "match", "api", "afr", "reason", "copy_budget_mib", "rules", "evidence", "tested", "notes")
EVIDENCE_KEYS = ("run", "detector", "log_sha256", "frames", "frames_with_cross", "resources", "max_reads",
                 "mib_per_frame", "max_copy_mib", "classes_seen", "uncleared_first_reads",
                 "mirrored_write_mib_per_frame", "simulated")
# characters that hide or reorder text (besides control characters)
HIDDEN = {0x200E, 0x200F, 0x2028, 0x2029, 0xFEFF, 0x061C} | set(range(0x202A, 0x202F)) | set(range(0x2066, 0x206A))
EXE_BAD = set('/\\:*?"<>|')
HEX64 = re.compile(r"[0-9a-f]{64}")
RUN_CHARS = re.compile(r"[A-Za-z0-9._/-]+")
DATE = re.compile(r"\d{4}-\d{2}-\d{2}")
INT64 = (-(1 << 63), (1 << 63) - 1)


class _Bad(Exception):
    """The first problem in one place of the file: where (a JSON path such as $.titles[0].api) and what."""

    def __init__(self, where, what):
        super().__init__(f"{where}: {what}")
        self.where, self.what = where, what


def file_path():
    return paths.config_dir() / FILE_NAME


# ---------- reading the text: the core parser's limits on top of Python's json ----------

def _depth_ok(text):
    """Nesting at most MAX_DEPTH (the top object is 1), checked on the text before parsing."""
    depth, in_str, esc = 0, False, False
    for c in text:
        if in_str:
            if esc:
                esc = False
            elif c == "\\":
                esc = True
            elif c == '"':
                in_str = False
        elif c == '"':
            in_str = True
        elif c in "{[":
            depth += 1
            if depth > MAX_DEPTH:
                return False
        elif c in "}]":
            depth -= 1
    return True


def _pairs(pairs):
    keys = [k for k, _ in pairs]
    dup = next((k for k in keys if keys.count(k) > 1), None)
    if dup is not None:
        raise ImportError_([t("import.dup_key", key=_short(dup))])
    if len(keys) > MAX_KEYS:
        raise ImportError_([t("titles.too_many_keys", limit=MAX_KEYS)])
    return dict(pairs)


def _int(s):
    if len(s) > MAX_NUMBER_CHARS:
        raise ImportError_([t("titles.number_long")])
    v = int(s)
    if not INT64[0] <= v <= INT64[1]:
        raise ImportError_([t("titles.number_range")])
    return v


def _float(s):
    if len(s) > MAX_NUMBER_CHARS:
        raise ImportError_([t("titles.number_long")])
    v = float(s)
    if v != v or v in (float("inf"), float("-inf")):
        raise ImportError_([t("titles.number_range")])
    return v


def _walk_limits(v):
    """Lists of at most MAX_ITEMS, and no lone surrogate (an escape such as \\ud800 with no partner) anywhere."""
    stack = [v]
    while stack:
        x = stack.pop()
        if isinstance(x, str):
            if any(0xD800 <= ord(c) <= 0xDFFF for c in x):
                raise ImportError_([t("titles.surrogate")])
        elif isinstance(x, list):
            if len(x) > MAX_ITEMS:
                raise ImportError_([t("titles.too_many", n=len(x), limit=MAX_ITEMS)])
            stack.extend(x)
        elif isinstance(x, dict):
            stack.extend(x.keys())
            stack.extend(x.values())


def load_text(data):
    """The JSON document in `data` (bytes), or ImportError_."""
    if len(data) > MAX_BYTES:
        raise ImportError_([t("titles.too_large_n", size=len(data), kib=MAX_BYTES // 1024)])
    if data.startswith(b"\xef\xbb\xbf"):
        raise ImportError_([t("titles.bom")])
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        raise ImportError_([t("import.not_utf8")])
    if not _depth_ok(text):
        raise ImportError_([t("import.too_deep")])
    try:
        doc = json.loads(text, object_pairs_hook=_pairs, parse_int=_int, parse_float=_float,
                         parse_constant=profile_io._no_constant)
    except ImportError_:
        raise
    except RecursionError:
        raise ImportError_([t("import.too_deep")])
    except ValueError as e:
        raise ImportError_([t("import.bad_json", error=_short(e, 80))])
    _walk_limits(doc)
    return doc


# ---------- checking the document ----------

def _type(v):
    return ("null" if v is None else "a boolean" if isinstance(v, bool) else "an integer" if isinstance(v, int)
            else "a number" if isinstance(v, float) else "a string" if isinstance(v, str)
            else "an array" if isinstance(v, list) else "an object")


def _keys(v, where, keys):
    if not isinstance(v, dict):
        raise _Bad(where, t("titles.must_be", want="an object", got=_type(v)))
    for k in v:
        if k not in keys:
            raise _Bad(f"{where}.{_short(k)}", t("titles.unknown_key"))
    for k in keys:
        if k not in v:
            raise _Bad(f"{where}.{k}", t("titles.missing_key"))


def _str(o, k, where):
    v = o[k]
    if not isinstance(v, str):
        raise _Bad(f"{where}.{k}", t("titles.must_be", want="a string", got=_type(v)))
    return v


def _intf(o, k, where, lo, hi):
    v = o[k]
    if not isinstance(v, int) or isinstance(v, bool):
        raise _Bad(f"{where}.{k}", t("titles.must_be", want="an integer", got=_type(v)))
    if not lo <= v <= hi:
        raise _Bad(f"{where}.{k}", t("titles.range", lo=lo, hi=hi))
    return v


def _num(o, k, where, lo, hi):
    v = o[k]
    if not isinstance(v, (int, float)) or isinstance(v, bool):
        raise _Bad(f"{where}.{k}", t("titles.must_be", want="a number", got=_type(v)))
    if not lo <= v <= hi:
        raise _Bad(f"{where}.{k}", t("titles.range", lo=lo, hi=hi))
    return v


def _text_problem(s, most, empty_ok):
    if not s:
        return "" if empty_ok else t("titles.empty")
    for c in s:
        o = ord(c)
        if o < 0x20 or 0x7F <= o <= 0x9F:
            return t("titles.control")
        if o in HIDDEN:
            return t("titles.hidden")
    if len(s) > most:
        return t("titles.long", n=most)
    if s[0] == " " or s[-1] == " ":
        return t("titles.spaces")
    return ""


def _date_problem(s):
    if not s:
        return ""
    if not DATE.fullmatch(s):
        return t("titles.date_form")
    y, m, d = int(s[:4]), int(s[5:7]), int(s[8:])
    dim = (31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31)
    if not (2000 <= y <= 2099 and 1 <= m <= 12 and 1 <= d <= dim[m - 1]) or \
            (m == 2 and d == 29 and not (y % 4 == 0 and (y % 100 != 0 or y % 400 == 0))):
        return t("titles.not_date")
    return ""


def _run_problem(s):
    if not s or len(s) > 200:
        return t("titles.run_len")
    if not RUN_CHARS.fullmatch(s):
        return t("titles.run_chars")
    if s[0] == "/" or s[-1] == "/" or any(part in ("", ".", "..") for part in s.split("/")):
        return t("titles.run_parts")
    return ""


def _evidence(v, where):
    _keys(v, where, EVIDENCE_KEYS)
    sim = v["simulated"]
    if not isinstance(sim, bool):
        raise _Bad(f"{where}.simulated", t("titles.must_be", want="a boolean", got=_type(sim)))
    if sim:
        raise _Bad(f"{where}.simulated", t("titles.simulated"))
    big = 1_000_000_000
    e = {"run": _str(v, "run", where), "detector": _str(v, "detector", where),
         "log_sha256": _str(v, "log_sha256", where), "frames": _intf(v, "frames", where, 1, big),
         "frames_with_cross": _intf(v, "frames_with_cross", where, 0, big),
         "resources": _intf(v, "resources", where, 0, 1_000_000), "max_reads": _intf(v, "max_reads", where, 0, 1_000_000),
         "mib_per_frame": _num(v, "mib_per_frame", where, 0, 1e6), "max_copy_mib": _num(v, "max_copy_mib", where, 0, 1e6),
         "simulated": False}
    cs = v["classes_seen"]
    if not isinstance(cs, list):
        raise _Bad(f"{where}.classes_seen", t("titles.must_be", want="an array", got=_type(cs)))
    for i, c in enumerate(cs):
        if not isinstance(c, str):
            raise _Bad(f"{where}.classes_seen[{i}]", t("titles.must_be", want="a string", got=_type(c)))
        if c not in CLASSES:
            raise _Bad(f"{where}.classes_seen[{i}]", t("titles.unknown_class"))
    e["classes_seen"] = list(cs)
    e["uncleared_first_reads"] = None if v["uncleared_first_reads"] is None else \
        _intf(v, "uncleared_first_reads", where, 0, 1_000_000)
    mw = v["mirrored_write_mib_per_frame"]
    if mw is not None:
        _keys(mw, f"{where}.mirrored_write_mib_per_frame", WRITE_CLASSES)
        mw = {k: _num(mw, k, f"{where}.mirrored_write_mib_per_frame", 0, 1e6) for k in WRITE_CLASSES}
    e["mirrored_write_mib_per_frame"] = mw
    return e


def _title(v, where):
    """One entry as a clean dict (the same keys), or _Bad with the first problem: the core's readTitle and
    validate, in its order."""
    _keys(v, where, TITLE_KEYS)
    d = {k: _str(v, k, where) for k in ("id", "name", "api", "afr", "reason", "tested", "notes")}
    _keys(v["match"], f"{where}.match", ("exe",))
    d["match"] = {"exe": _str(v["match"], "exe", f"{where}.match")}
    if d["api"] not in APIS:
        raise _Bad(f"{where}.api", t("titles.one_of", allowed=", ".join(APIS)))
    if d["afr"] not in AFR:
        raise _Bad(f"{where}.afr", t("titles.one_of", allowed=", ".join(AFR)))
    d["copy_budget_mib"] = None if v["copy_budget_mib"] is None else _num(v, "copy_budget_mib", where, 0, MAX_BUDGET)
    rv = v["rules"]
    if not isinstance(rv, dict):
        raise _Bad(f"{where}.rules", t("titles.must_be", want="an object", got=_type(rv)))
    for k, a in rv.items():
        if k not in CLASSES:
            raise _Bad(f"{where}.rules.{_short(k)}", t("titles.unknown_class"))
        if not isinstance(a, str):
            raise _Bad(f"{where}.rules.{k}", t("titles.must_be", want="a string", got=_type(a)))
        if a not in ACTIONS:
            raise _Bad(f"{where}.rules.{k}", t("titles.one_of", allowed=", ".join(ACTIONS)))
    d["rules"] = dict(rv)
    d["evidence"] = None if v["evidence"] is None else _evidence(v["evidence"], f"{where}.evidence")

    # validate(): the fields, then the evidence, then the rules for each afr value
    i = d["id"]
    if not (1 <= len(i) <= 64) or not re.fullmatch(r"[a-z0-9-]+", i):
        raise _Bad(f"{where}.id", t("titles.bad_id"))
    if i[0] == "-" or i[-1] == "-":
        raise _Bad(f"{where}.id", t("titles.id_dash"))
    for k, most, empty_ok in (("name", 80, False),):
        p = _text_problem(d[k], most, empty_ok)
        if p:
            raise _Bad(f"{where}.{k}", p)
    exe = d["match"]["exe"]
    p = _text_problem(exe, 255, False)
    if not p and len(exe.encode("utf-8")) > 255:
        p = t("titles.exe_bytes")
    if not p and (exe in (".", "..") or any(c in EXE_BAD for c in exe)):
        p = t("titles.exe_name")
    if p:
        raise _Bad(f"{where}.match.exe", p)
    for k in ("reason", "notes"):
        p = _text_problem(d[k], 400, True)
        if p:
            raise _Bad(f"{where}.{k}", p)
    p = _date_problem(d["tested"])
    if p:
        raise _Bad(f"{where}.tested", p)
    any_rule = bool(d["rules"])
    refuse_rule = "refuse" in d["rules"].values()
    e = d["evidence"]
    if e:
        ew = f"{where}.evidence"
        p = _run_problem(e["run"])
        if p:
            raise _Bad(f"{ew}.run", p)
        if e["detector"] != DETECTOR:
            raise _Bad(f"{ew}.detector", t("titles.detector", detector=DETECTOR))
        if not HEX64.fullmatch(e["log_sha256"]):
            raise _Bad(f"{ew}.log_sha256", t("titles.sha"))
        if e["frames_with_cross"] > e["frames"]:
            raise _Bad(f"{ew}.frames_with_cross", t("titles.more_than_frames"))
        order = [CLASSES.index(c) for c in e["classes_seen"]]
        if order != sorted(set(order)):
            raise _Bad(f"{ew}.classes_seen", t("titles.sorted"))
        none = e["resources"] == 0
        if none != (not e["classes_seen"]) or none != (e["frames_with_cross"] == 0) or \
                (none and e["max_reads"] != 0) or (none and e["max_copy_mib"] != 0):
            raise _Bad(f"{ew}.resources", t("titles.counts"))
        if len(e["classes_seen"]) > e["resources"]:
            raise _Bad(f"{ew}.classes_seen", t("titles.more_classes"))
        if e["mib_per_frame"] > 0 and none:
            raise _Bad(f"{ew}.mib_per_frame", t("titles.counts"))
    if d["afr"] == "allowed":
        if not e:
            raise _Bad(f"{where}.evidence", t("titles.allowed_evidence"))
        if d["reason"]:
            raise _Bad(f"{where}.reason", t("titles.allowed_reason"))
        if refuse_rule:
            raise _Bad(f"{where}.rules", t("titles.allowed_refuse"))
        if e["frames"] < MIN_DETECT_FRAMES:
            raise _Bad(f"{where}.evidence.frames", t("titles.allowed_frames", n=MIN_DETECT_FRAMES))
        for c in e["classes_seen"]:
            if d["rules"].get(c, "copy") != "copy":
                raise _Bad(f"{where}.rules.{c}", t("titles.allowed_copy"))
        if e["classes_seen"]:
            if d["copy_budget_mib"] is None:
                raise _Bad(f"{where}.copy_budget_mib", t("titles.allowed_budget"))
            if e["max_copy_mib"] > d["copy_budget_mib"]:
                raise _Bad(f"{where}.copy_budget_mib", t("titles.below_max_copy"))
    elif d["afr"] == "refused":
        if not d["reason"]:
            raise _Bad(f"{where}.reason", t("titles.refused_reason"))
    else:
        if e:
            raise _Bad(f"{where}.evidence", t("titles.untested_evidence"))
        if any_rule:
            raise _Bad(f"{where}.rules", t("titles.untested_rules"))
    return d


def check(doc):
    """The checked titles of a parsed document, or ImportError_ listing the first problem of each entry
    (at most MAX_ERRORS, then a count). The whole file or nothing, like the core loader."""
    try:
        _keys(doc, "$", TOP_KEYS)
        if _str(doc, "format", "$") != FORMAT:
            raise _Bad("$.format", t("titles.bad_format", format=FORMAT))
        v = _intf(doc, "version", "$", 0, 1_000_000)
        if v != VERSION:
            raise _Bad("$.version", t("titles.version", version=v, ours=VERSION))
        if not isinstance(doc["titles"], list):
            raise _Bad("$.titles", t("titles.must_be", want="an array", got=_type(doc["titles"])))
    except _Bad as b:
        raise ImportError_([t("titles.at", where=b.where, what=b.what)])
    errs, out, ids, pairs = [], [], set(), set()
    for i, raw in enumerate(doc["titles"]):
        where = f"$.titles[{i}]"
        try:
            d = _title(raw, where)
            if d["id"] in ids:
                raise _Bad(f"{where}.id", t("titles.dup_id", id=d["id"]))
            key = (d["match"]["exe"].translate(_ASCII_LOWER), d["api"])
            if key in pairs:
                raise _Bad(f"{where}.match.exe", t("titles.dup_exe_api"))
            ids.add(d["id"])
            pairs.add(key)
            out.append(d)
        except _Bad as b:
            errs.append(t("titles.at", where=b.where, what=b.what))
    if errs:
        more = len(errs) - MAX_ERRORS
        raise ImportError_(errs[:MAX_ERRORS] + ([t("titles.more_errors", n=more)] if more > 0 else []))
    return out


_ASCII_LOWER = {c: c + 32 for c in range(ord("A"), ord("Z") + 1)}


def parse(data):
    """The titles in `data` (bytes or str) as a list of checked dicts, or ImportError_."""
    if isinstance(data, str):
        data = data.encode("utf-8", "surrogatepass")
    return check(load_text(data))


def read(path):
    return parse(profile_io.read_file(path, MAX_BYTES, "titles.too_large_n"))


# ---------- the app's copy ----------

def load():
    """{"titles": [...], "error": "", "file": path}. A missing file is an empty list; a broken one is an empty
    list with the reason (the app keeps running; importing a good file replaces it)."""
    f = file_path()
    out = {"titles": [], "error": "", "file": str(f)}
    if not fileio.exists(f):
        return out
    try:
        out["titles"] = read(f)
    except ImportError_ as e:
        out["error"] = t("titles.own_broken", reason=e.errors[0] if e.errors else "")
    return out


_cache = {"key": None, "titles": []}


def current():
    """The app's titles, read again only when the file changed."""
    f = file_path()
    try:
        st = f.stat()
        key = (str(f), st.st_mtime_ns, st.st_size)
    except OSError:
        key = (str(f), None, None)
    if _cache["key"] != key:
        _cache["key"], _cache["titles"] = key, load()["titles"] if key[1] is not None else []
    return _cache["titles"]


def match(name, titles=None):
    """Every entry whose match.exe is the file name `name` (ASCII case ignored), one per API."""
    if not name:
        return []
    low = Path(str(name).replace("\\", "/")).name.translate(_ASCII_LOWER)
    return [e for e in (titles if titles is not None else current())
            if e["match"]["exe"].translate(_ASCII_LOWER) == low]


def decide(exe, api, titles=None):
    """What the render build decides for `exe` (the program's file name) with `api`, as core/profile's decide():
    (two_gpus, why) with why = "allowed" | "refused" | "untested" | "none" (no entry: one GPU). The first entry
    with the same API and the same file name, ASCII case ignored, decides; only "allowed" splits frames."""
    key = str(exe).translate(_ASCII_LOWER)
    for e in (titles if titles is not None else current()):
        if e["api"] == api and e["match"]["exe"].translate(_ASCII_LOWER) == key:
            return e["afr"] == "allowed", e["afr"]
    return False, "none"


def for_profile(p, titles=None):
    """The entries for a profile: by its .exe (Windows games), or by the program of its command (Linux games)."""
    if p.kind == "wine":
        return match(p.exe, titles)
    if p.kind == "native" and p.command.strip():
        return match(p.command.strip().split()[0].strip("'\""), titles)
    return []


def env_for(p):
    """{O2G_TITLE_PROFILES: path} for a two-GPU launch when the app has a valid copy, else {}. Only the path:
    the render build reads the file itself."""
    if p.enabled and current() and fileio.is_file(file_path()):
        return {ENV: str(file_path())}
    return {}


def text(titles):
    return json.dumps({"format": FORMAT, "version": VERSION, "titles": titles}, indent=2, ensure_ascii=False) + "\n"


def summary(titles):
    return {s: sum(1 for e in titles if e["afr"] == s) for s in AFR}


def preview(path):
    """What importing `path` would do, without writing anything:
    {ok, errors, count, allowed, refused, untested, current}. `current` = how many titles it replaces."""
    cur = len(load()["titles"]) if fileio.exists(file_path()) else 0
    try:
        got = read(path)
    except ImportError_ as e:
        return {"ok": False, "errors": e.errors, "count": 0, "allowed": 0, "refused": 0, "untested": 0, "current": cur}
    return {"ok": True, "errors": [], "count": len(got), **summary(got), "current": cur}


def import_file(path):
    """Check `path` and replace the app's copy with it (written again from the checked entries, not copied).
    Returns (count, errors)."""
    try:
        got = read(path)
    except ImportError_ as e:
        return 0, e.errors
    fileio.atomic_write(file_path(), text(got))
    _cache["key"] = None
    return len(got), []


def export_file(dest):
    """Write the app's copy to `dest` (SUFFIX added when it has no .json). Returns the path."""
    dest = fileio.expand(dest)
    if not dest.name.endswith(".json"):
        dest = dest.with_name(dest.name + SUFFIX)
    fileio.atomic_write(dest, text(load()["titles"]))
    return dest
