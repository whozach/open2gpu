#!/usr/bin/env python3
"""Mutation check of the title profile loader and builder: each mutant below breaks one rule
in core/profile/title_profile.cpp; the profile tests (core/tests/profile_tests.cpp on the
shared case files) must fail for every one. A mutant that survives means a rule no test holds.

usage: python3 -I profile_mutants.py [CXX]   (default c++; builds in a temporary folder)
SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CORE = os.path.dirname(HERE)
SRC = os.path.join(CORE, "profile", "title_profile.cpp")

# (name, original text, replacement), or (name, [(original, replacement), ...], None) for a rule
# checked in two places; each original must occur exactly once.
MUTANTS = [
    ("simulated evidence accepted by the loader",
     'if (x.simulated) return e.bad(e.path + ".simulated", "built from SIMULATED runs: a rehearsal is never evidence");',
     ""),
    ("simulated evidence accepted by validate",
     'if (e.simulated) return f(ep + "simulated", "built from SIMULATED runs: a rehearsal is never evidence");', ""),
    ("simulated run built", 'if (in.simulated) return fail(', 'if (false) return fail('),
    ("logical-owner run built", "    if (d.logical)\n        return fail(", "    if (false)\n        return fail("),
    ("logical marker on the detection-on line ignored",
     'if (line.find("logical owners") != std::string_view::npos) d.logical = true;', ""),
    ("logical owners line ignored",
     'if (line.find("O2G: step F owners: logical") != std::string_view::npos) d.logical = true;', ""),
    ("work line: indirect may exceed the total", "b <= a && e <= c", "true"),
    ("work line: trailing text accepted", "!readU64(line, p, n) || !expect(line, p, \" frames\") || p != line.size())",
     "!readU64(line, p, n) || !expect(line, p, \" frames\"))"),
    ("cross position: order not checked", "mn >= 0 && mn <= md && md <= p90 && p90 <= 1", "mn >= 0"),
    ("cross position: none accepted with frames", "    if (n == 0) {\n        if (!expect(line, p, \"none\")",
     "    if (n == 0 || line.substr(p, 4) == \"none\") {\n        if (!expect(line, p, \"none\")"),
    ("a second work line accepted", "d.mirroredLines > 1 || d.workLines > 1 ||", "d.mirroredLines > 1 ||"),
    ("a second cross-position line accepted", "d.workLines > 1 || d.crossPosLines > 1)", "d.workLines > 1)"),
    ("a broken work line ignored", "            if (!parseWorkLine(line, d)) ++d.brokenCounterLines;",
     "            parseWorkLine(line, d);"),
    ("a broken cross-position line ignored", "            if (!parseCrossPosLine(line, d)) ++d.brokenCounterLines;",
     "            parseCrossPosLine(line, d);"),
    ("unknown keys accepted", 'if (!known) return bad(path + "." + kv.first, "unknown key");', ""),
    ("duplicate keys accepted", 'if (!keys.insert(k).second) return fail(path + "." + k, "duplicate key");',
     "keys.insert(k);"),
    ("duplicate ids accepted", "if (!ids.insert(t.id).second) {", "if (!ids.insert(t.id).second && false) {"),
    ("same exe and api twice accepted", "if (!matches.insert({lowerAscii(t.exe), int(t.api)}).second) {",
     "if (!matches.insert({t.exe, int(t.api)}).second) {"),
    ("control characters accepted", "if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) return \"control character\";", ""),
    ("bidi characters accepted", "cp == 0x2028 || cp == 0x2029 || cp == 0xFEFF || cp == 0x061C)", "false)"),
    ("budget upper bound (loader and entry check)", [
        ("if (t.copyBudgetMib && !(*t.copyBudgetMib >= 0 && *t.copyBudgetMib <= kMaxBudgetMib))", "if (false)"),
        ("if (!o.number(\"copy_budget_mib\", 0, kMaxBudgetMib, d)) return false;",
         "if (!o.number(\"copy_budget_mib\", 0, 1e9, d)) return false;")], None),
    ("budget below need accepted", 'if (e.maxCopyMib > *t.copyBudgetMib) return f(', 'if (false) return f('),
    ("allowed without evidence", 'if (!t.evidence) return f("evidence", "\\"allowed\\" needs evidence from a detection run");',
     'if (!t.evidence) return "";'),
    ("seen class may be recompute", "if (t.rule(c) != Action::Copy)", "if (t.rule(c) == Action::Refuse)"),
    ("refused without reason", 'if (t.reason.empty()) return f("reason", "\\"refused\\" needs a reason");', ""),
    ("few frames allowed", "if (e.frames < kMinDetectFrames)\n                return f(", "if (false)\n                return f("),
    ("version not checked", "if (ver != uint64_t(kVersion)) {", "if (ver > 2) {"),
    ("trailing text accepted", 'if (p_ != t_.size()) return fail("$", "text after the end of the document");', ""),
    ("leading zero accepted", 'if (p_ < t_.size() && t_[p_] >= \'0\' && t_[p_] <= \'9\') return fail(path, "leading zero");', ""),
    ("lone surrogate accepted", 'if (cp >= 0xDC00 && cp <= 0xDFFF) return fail(path, "lone low surrogate");', ""),
    ("depth not limited", "if (depth > kMaxDepth) return fail(path, \"nested too deep\");\n        v.t = JValue::Arr;",
     "v.t = JValue::Arr;"),
    ("bad UTF-8 accepted", "if (bad != std::string_view::npos) {\n        r.error = \"$: not valid UTF-8",
     "if (false) {\n        r.error = \"$: not valid UTF-8"),
    ("size cap off", "if (text.size() > kMaxFileBytes) {", "if (text.size() > 64 * kMaxFileBytes) {"),
    ("exe may be a path", "if (c == '/' || c == '\\\\' || c == ':'", "if (c == '*'"),
    ("run may leave the root", 'if (seg.empty() || seg == "." || seg == "..") return', "if (seg.empty()) return"),
    ("rejected file keeps titles", "        if (!readTitle(ts.a[i], path, t, r.error)) {\n            r.profiles.titles.clear();",
     "        if (!readTitle(ts.a[i], path, t, r.error)) {"),
    ("budget compares the average", "if (e.classesSeen.empty() || e.maxCopyMib <= budget) {",
     "if (e.classesSeen.empty() || e.mibPerFrame <= budget) {"),
    ("KiB not rounded up", "kib += c.kib + 1;", "kib += c.kib;"),
    ("crossing count not checked", "if (d.crosses.size() != d.resources)", "if (false)"),
    ("two summaries accepted", "if (d.summaries > 1) return fail(", "if (false) return fail("),
    ("UAV texture as plain texture", "if (tex && (c.bind & 0x80)) return ResClass::UavTexture;", ""),
    ("depth before render target swapped", "if (c.bind & 0x40) return ResClass::DepthStencil;", ""),
    ("SIMULATED file below not seen", 'if (fn == "SIMULATED") {', 'if (fn == "SIMULATED-x") {'),
    ("SIMULATED parent not seen", 'if (fs::exists(fs::symlink_status(d / "SIMULATED", ec))) out.push_back',
     'if (false) out.push_back'),
    ("simulated json value not read", 'if (p < text.size() && text[p] == \':\' && truthyJsonValue(text, p + 1)) return true;', ""),
    ("cut json read as not simulated", "if (p >= s.size()) return true;  // cut file: fail closed",
     "if (p >= s.size()) return false;"),
    ("decision ignores the API", "if (t.api == api && lowerAscii(t.exe) == key) {", "if (lowerAscii(t.exe) == key) {"),
    ("decision allows untested", "d.afr = t.afr == Afr::Allowed;", "d.afr = t.afr != Afr::Refused;"),
    ("log hash ignores names", 'hashIn += rel + "\\n" + std::to_string(text.size()) + "\\n" + text;', "hashIn += text;"),
    ("sha256 round constant", "0x428a2f98, 0x71374491", "0x428a2f98, 0x71374490"),
    ("untested may carry evidence", 'if (t.evidence) return f("evidence", "must be null when \\"untested\\"");', ""),
]


def main():
    cxx = sys.argv[1] if len(sys.argv) > 1 else "c++"
    src = open(SRC).read()
    test_src = os.path.join(HERE, "profile_tests.cpp")
    cases = os.path.join(CORE, "profile", "cases")
    with tempfile.TemporaryDirectory() as tmp:
        os.makedirs(os.path.join(tmp, "profile"))
        shutil.copy(os.path.join(CORE, "profile", "title_profile.h"), os.path.join(tmp, "profile"))
        exe = os.path.join(tmp, "t")
        flags = ["-std=c++17", "-O1", "-w", "-I", tmp]

        def build_and_run(text):
            with open(os.path.join(tmp, "profile", "title_profile.cpp"), "w") as f:
                f.write(text)
            b = subprocess.run(["nice", "-n", "19", cxx, *flags, os.path.join(tmp, "profile", "title_profile.cpp"),
                                test_src, "-o", exe], capture_output=True, text=True)
            if b.returncode != 0:
                return None, b.stderr[-400:]
            r = subprocess.run([exe, cases], capture_output=True, text=True, timeout=300,
                               env={**os.environ, "O2G_FUZZ_SEED": "7"})
            return r.returncode, r.stdout[-300:]

        rc, out = build_and_run(src)
        if rc != 0:
            print("the unmutated source does not pass:", out)
            return 1
        caught = 0
        survivors = []
        for name, old, new in MUTANTS:
            pairs = old if isinstance(old, list) else [(old, new)]
            stale = [o for o, _ in pairs if src.count(o) != 1]
            if stale:
                print(f"STALE mutant '{name}': its text does not occur exactly once")
                survivors.append(name)
                continue
            text = src
            for o, n in pairs:
                text = text.replace(o, n)
            rc, out = build_and_run(text)
            if rc is None:
                print(f"BUILD mutant '{name}' does not compile: {out}")
                survivors.append(name)
            elif rc == 0:
                print(f"SURVIVED '{name}'")
                survivors.append(name)
            else:
                caught += 1
        print(f"profile mutants: {caught}/{len(MUTANTS)} caught")
        return 1 if survivors else 0


if __name__ == "__main__":
    sys.exit(main())
