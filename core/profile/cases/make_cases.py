#!/usr/bin/env python3
"""Writes the shared title-profile case files (docs/title-profiles.md) into this folder.

Every reader of the format (the core loader, the app's importer) must accept each ok-*.json
and reject each bad-*.json; expected.tsv names the JSON path of the fault the core loader
reports first. All titles and numbers are example data, not measurements.
usage: python3 -I make_cases.py   (rewrites the files; commit them with this script)
SPDX-License-Identifier: MIT
"""
import copy
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
H64 = "0123456789abcdef" * 4


def base():
    return {"format": "open2gpu-title-profiles", "version": 1, "titles": [
        {"id": "example-allowed", "name": "Example title A", "match": {"exe": "ExampleA.exe"}, "api": "d3d11",
         "afr": "allowed", "reason": "", "copy_budget_mib": 16,
         "rules": {"render-target": "recompute", "texture": "copy"},
         "evidence": {"run": "runs/example-a/r4-detect", "detector": "step-f-v1", "log_sha256": H64,
                      "frames": 1200, "frames_with_cross": 1180, "resources": 1, "max_reads": 1,
                      "mib_per_frame": 3.6875, "max_copy_mib": 3.751, "classes_seen": ["texture"],
                      "uncleared_first_reads": None, "mirrored_write_mib_per_frame": None, "simulated": False},
         "tested": "2026-12-01", "notes": "example data"},
        {"id": "example-refused", "name": "Example title B", "match": {"exe": "ExampleB.exe"}, "api": "d3d12",
         "afr": "refused", "reason": "example: video decode objects cannot be mirrored", "copy_budget_mib": None,
         "rules": {}, "evidence": None, "tested": "", "notes": ""},
        {"id": "example-untested", "name": "Example title C", "match": {"exe": "ExampleC.exe"}, "api": "vulkan",
         "afr": "untested", "reason": "", "copy_budget_mib": None, "rules": {}, "evidence": None, "tested": "",
         "notes": ""}]}


def dump(doc):
    return json.dumps(doc, indent=2, ensure_ascii=False) + "\n"


def mutate(fn):
    d = base()
    fn(d)
    return dump(d)


def t0(d):
    return d["titles"][0]


def setp(path, value):
    def f(d):
        cur = d
        for k in path[:-1]:
            cur = cur[k]
        cur[path[-1]] = value
    return f


def delp(path):
    def f(d):
        cur = d
        for k in path[:-1]:
            cur = cur[k]
        del cur[path[-1]]
    return f


def with_counters(d):
    e = t0(d)["evidence"]
    e["uncleared_first_reads"] = 2
    e["mirrored_write_mib_per_frame"] = {"constant": 0.5, "vertex-index": 1.25, "texture": 0, "persistent": 0.125}


OK = {
    "ok-base.json": dump(base()),
    "ok-empty-titles.json": dump({"format": "open2gpu-title-profiles", "version": 1, "titles": []}),
    "ok-unicode-name.json": mutate(setp(["titles", 0, "name"], "Ex\u00e9mple \u6771\u4eac \U0001F3AE")),
    "ok-escaped-name.json": dump(base()).replace('"Example title A"', '"Example \\u00e9 \\ud83c\\udfae \\/ title"'),
    "ok-crlf.json": dump(base()).replace("\n", "\r\n"),
    "ok-counters.json": mutate(with_counters),
    "ok-budget-fraction.json": mutate(setp(["titles", 0, "copy_budget_mib"], 3.751)),
    "ok-no-copies-null-budget.json": mutate(lambda d: (
        setp(["titles", 0, "copy_budget_mib"], None)(d),
        t0(d)["evidence"].update({"frames_with_cross": 0, "resources": 0, "max_reads": 0, "mib_per_frame": 0,
                                  "max_copy_mib": 0, "classes_seen": []}),
        t0(d).update({"rules": {"texture": "recompute"}}))),
}

dup_key = dump(base()).replace('"notes": "example data"', '"notes": "example data",\n      "notes": "again"', 1)
two = base()
two["titles"][1]["id"] = "example-allowed"
same_exe = base()
same_exe["titles"][1]["match"]["exe"] = "examplea.EXE"
same_exe["titles"][1]["api"] = "d3d11"
deep = dump(base()).replace('"notes": "example data"', '"notes": ' + "[" * 9 + "]" * 9, 1)

BAD = {  # file: (text, JSON path of the first fault)
    "bad-unknown-top-key.json": (mutate(setp(["extra"], 1)), "$.extra"),
    "bad-unknown-title-key.json": (mutate(setp(["titles", 0, "status"], "works")), "$.titles[0].status"),
    "bad-missing-key.json": (mutate(delp(["titles", 0, "notes"])), "$.titles[0].notes"),
    "bad-duplicate-key.json": (dup_key, "$.titles[0].notes"),
    "bad-version-string.json": (mutate(setp(["version"], "1")), "$.version"),
    "bad-version-2.json": (mutate(setp(["version"], 2)), "$.version"),
    "bad-format.json": (mutate(setp(["format"], "open2gpu-titles")), "$.format"),
    "bad-id-upper.json": (mutate(setp(["titles", 0, "id"], "Example-A")), "$.titles[0].id"),
    "bad-id-long.json": (mutate(setp(["titles", 0, "id"], "a" * 65)), "$.titles[0].id"),
    "bad-id-hyphen-end.json": (mutate(setp(["titles", 0, "id"], "example-")), "$.titles[0].id"),
    "bad-name-control.json": (mutate(setp(["titles", 0, "name"], "Example\u0007")), "$.titles[0].name"),
    "bad-name-bidi.json": (mutate(setp(["titles", 0, "name"], "Example \u202eA")), "$.titles[0].name"),
    "bad-name-long.json": (mutate(setp(["titles", 0, "name"], "x" * 81)), "$.titles[0].name"),
    "bad-name-empty.json": (mutate(setp(["titles", 0, "name"], "")), "$.titles[0].name"),
    "bad-exe-path.json": (mutate(setp(["titles", 0, "match", "exe"], "C:\\Games\\a.exe")), "$.titles[0].match.exe"),
    "bad-exe-dotdot.json": (mutate(setp(["titles", 0, "match", "exe"], "../a.exe")), "$.titles[0].match.exe"),
    "bad-match-extra.json": (mutate(setp(["titles", 0, "match", "path"], "x")), "$.titles[0].match.path"),
    "bad-api.json": (mutate(setp(["titles", 0, "api"], "metal")), "$.titles[0].api"),
    "bad-afr.json": (mutate(setp(["titles", 0, "afr"], "works")), "$.titles[0].afr"),
    "bad-budget-negative.json": (mutate(setp(["titles", 0, "copy_budget_mib"], -1)), "$.titles[0].copy_budget_mib"),
    "bad-budget-large.json": (mutate(setp(["titles", 0, "copy_budget_mib"], 4097)), "$.titles[0].copy_budget_mib"),
    "bad-budget-string.json": (mutate(setp(["titles", 0, "copy_budget_mib"], "16")), "$.titles[0].copy_budget_mib"),
    "bad-budget-nan.json": (dump(base()).replace('"copy_budget_mib": 16', '"copy_budget_mib": NaN', 1),
                            "$.titles[0].copy_budget_mib"),
    "bad-budget-leading-zero.json": (dump(base()).replace('"copy_budget_mib": 16', '"copy_budget_mib": 016', 1),
                                     "$.titles[0].copy_budget_mib"),
    "bad-budget-below-need.json": (mutate(setp(["titles", 0, "copy_budget_mib"], 3)), "$.titles[0].copy_budget_mib"),
    "bad-allowed-null-budget-with-copies.json": (mutate(setp(["titles", 0, "copy_budget_mib"], None)),
                                                 "$.titles[0].copy_budget_mib"),
    "bad-simulated.json": (mutate(setp(["titles", 0, "evidence", "simulated"], True)),
                           "$.titles[0].evidence.simulated"),
    "bad-simulated-string.json": (mutate(setp(["titles", 0, "evidence", "simulated"], "no")),
                                  "$.titles[0].evidence.simulated"),
    "bad-allowed-no-evidence.json": (mutate(setp(["titles", 0, "evidence"], None)), "$.titles[0].evidence"),
    "bad-allowed-seen-class-recompute.json": (mutate(setp(["titles", 0, "rules", "texture"], "recompute")),
                                              "$.titles[0].rules.texture"),
    "bad-allowed-refuse-rule.json": (mutate(setp(["titles", 0, "rules", "stream-out"], "refuse")), "$.titles[0].rules"),
    "bad-allowed-reason.json": (mutate(setp(["titles", 0, "reason"], "why")), "$.titles[0].reason"),
    "bad-allowed-few-frames.json": (mutate(lambda d: t0(d)["evidence"].update({"frames": 99, "frames_with_cross": 50})),
                                    "$.titles[0].evidence.frames"),
    "bad-refused-no-reason.json": (mutate(setp(["titles", 1, "reason"], "")), "$.titles[1].reason"),
    "bad-untested-evidence.json": (mutate(lambda d: d["titles"][2].update(
        {"evidence": copy.deepcopy(t0(d)["evidence"])})), "$.titles[2].evidence"),
    "bad-untested-rules.json": (mutate(setp(["titles", 2, "rules"], {"texture": "copy"})), "$.titles[2].rules"),
    "bad-duplicate-id.json": (dump(two), "$.titles[1].id"),
    "bad-duplicate-exe-api.json": (dump(same_exe), "$.titles[1].match.exe"),
    "bad-trailing-text.json": (dump(base()) + "{}", "$"),
    "bad-bom.json": ("\ufeff" + dump(base()), "$"),
    "bad-utf8.json": (dump(base()).replace("Example title A", "Example \udcff title A"), "$"),
    "bad-lone-surrogate.json": (dump(base()).replace('"Example title A"', '"Example \\ud800 A"', 1), "$.titles[0].name"),
    "bad-deep.json": (deep, "$.titles[0].notes*"),
    "bad-name-zwnbsp.json": (mutate(setp(["titles", 0, "name"], "Example\ufeffA")), "$.titles[0].name"),
    "bad-notes-line-separator.json": (mutate(setp(["titles", 0, "notes"], "one\u2028two")), "$.titles[0].notes"),
    "bad-lone-low-surrogate.json": (dump(base()).replace('"Example title A"', '"Example \\udc00 A"', 1),
                                    "$.titles[0].name"),
    # a simulated entry is reported as such before any other fault in its evidence
    "bad-simulated-and-bad-run.json": (mutate(lambda d: t0(d)["evidence"].update({"simulated": True, "frames": "1200"})),
                                       "$.titles[0].evidence.simulated"),
    "bad-date.json": (mutate(setp(["titles", 0, "tested"], "2026-02-30")), "$.titles[0].tested"),
    "bad-run-absolute.json": (mutate(setp(["titles", 0, "evidence", "run"], "/runs/a")), "$.titles[0].evidence.run"),
    "bad-run-dotdot.json": (mutate(setp(["titles", 0, "evidence", "run"], "runs/../../a")), "$.titles[0].evidence.run"),
    "bad-sha-upper.json": (mutate(setp(["titles", 0, "evidence", "log_sha256"], H64.upper())),
                           "$.titles[0].evidence.log_sha256"),
    "bad-detector.json": (mutate(setp(["titles", 0, "evidence", "detector"], "step-f-v2")),
                          "$.titles[0].evidence.detector"),
    "bad-rule-class.json": (mutate(setp(["titles", 0, "rules", "g-buffer"], "copy")), "$.titles[0].rules.g-buffer"),
    "bad-rule-action.json": (mutate(setp(["titles", 0, "rules", "texture"], "skip")), "$.titles[0].rules.texture"),
    "bad-frames-with-cross.json": (mutate(setp(["titles", 0, "evidence", "frames_with_cross"], 1201)),
                                   "$.titles[0].evidence.frames_with_cross"),
    "bad-frames-float.json": (mutate(setp(["titles", 0, "evidence", "frames"], 1200.5)), "$.titles[0].evidence.frames"),
    "bad-resources-disagree.json": (mutate(setp(["titles", 0, "evidence", "classes_seen"], [])),
                                    "$.titles[0].evidence.resources"),
    "bad-counter-negative.json": (mutate(lambda d: (with_counters(d),
                                                    t0(d)["evidence"].update({"uncleared_first_reads": -1}))),
                                  "$.titles[0].evidence.uncleared_first_reads"),
    "bad-mirrored-missing-class.json": (mutate(lambda d: (with_counters(d),
                                                          t0(d)["evidence"]["mirrored_write_mib_per_frame"].pop("texture"))),
                                        "$.titles[0].evidence.mirrored_write_mib_per_frame.texture"),
    "bad-titles-object.json": (mutate(setp(["titles"], {})), "$.titles"),
    "bad-empty.json": ("", "$"),
    "bad-top-array.json": ("[]\n", "$"),
}


def main():
    for f in os.listdir(HERE):
        if f.endswith(".json"):
            os.unlink(os.path.join(HERE, f))
    rows = []
    for name, text in OK.items():
        rows.append(f"{name}\tok\t-")
        with open(os.path.join(HERE, name), "w", encoding="utf-8", errors="surrogateescape", newline="") as f:
            f.write(text)
    for name, (text, path) in BAD.items():
        rows.append(f"{name}\treject\t{path}")
        with open(os.path.join(HERE, name), "w", encoding="utf-8", errors="surrogateescape", newline="") as f:
            f.write(text)
    with open(os.path.join(HERE, "expected.tsv"), "w") as f:
        f.write("# file\tok|reject\tJSON path of the first fault (core loader)\n" + "\n".join(sorted(rows)) + "\n")
    print(f"{len(OK)} ok, {len(BAD)} reject")


if __name__ == "__main__":
    main()
