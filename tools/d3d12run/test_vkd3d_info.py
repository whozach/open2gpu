#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Open2GPU: test of tools/d3d12run/vkd3d-env.sh and vkd3d-info.sh (files only, no GPU, no Wine).

vkd3d-env.sh: no_descriptor_heap is added to VKD3D_CONFIG in every arm, other flags kept, never twice
(vkd3d-proton splits at ',' and ';'), VKD3D_DEBUG=info unless set, the log goes to the run folder.
vkd3d-info.sh: the descriptor path from made-up vkd3d logs (heap, descriptor buffer, descriptor sets,
unknown; Windows line ends), the fork marker of a DLL, Proton's version file, and --compare of two arms.
  --mutants-only   run only the mutation check (each mutant must make the tests fail)
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.environ.get("O2G_TEST_D3D12RUN_ROOT", HERE)
failed = 0
checks = 0


def check(cond, what):
    global failed, checks
    checks += 1
    if not cond:
        failed += 1
        print("FAIL:", what)


def sh(script, env=None, cwd=None):
    e = {k: v for k, v in os.environ.items() if not k.startswith("VKD3D_")}
    e.update(env or {})
    # bytes, decoded here: text mode would turn a stray "\r" into a line end and hide it
    r = subprocess.run(["bash", "-c", script], env=e, cwd=cwd, capture_output=True, timeout=60)
    return r.returncode, r.stdout.decode("utf-8", "replace"), r.stderr.decode("utf-8", "replace")


def info(log, env=None, dll="", ver=""):
    rc, out, err = sh('bash "$T/vkd3d-info.sh" "$L" "$D" "$V"', dict(env or {}, T=ROOT, L=log, D=dll, V=ver))
    kv = dict(line.split("=", 1) for line in out.split("\n") if "=" in line)
    return rc, kv


def merged(value):
    env = {"T": ROOT}
    script = '. "$T/vkd3d-env.sh"; vkd3d_config_with_no_heap "$V"'
    env["V"] = value
    return sh(script, env)[1].rstrip("\n")


HEAP_LOG = ("12a:info:vkd3d_bindless_state_init_heap: VK_EXT_descriptor_heap enabled (32 / 16 size, raw uav counter on).\r\n"
            "12a:info:d3d12_device_init: something else\r\n")
BUF_LOG = ("12a:info:vkd3d_bindless_set_info: Device supports VK_EXT_descriptor_buffer!\n"
           "12a:info:vkd3d_bindless_set_info: Device supports VK_EXT_descriptor_buffer!\n"
           "12a:info:x: Device supports VK_EXT_mutable_descriptor_type.\n")
SETS_LOG = "12a:info:x: Device supports VK_VALVE_mutable_descriptor_type.\n"
NONE_LOG = "12a:err:x: something failed.\n"


def test_env(tmp):
    check(merged("") == "no_descriptor_heap", "empty VKD3D_CONFIG")
    check(merged("dxr") == "dxr,no_descriptor_heap", "other flag kept")
    check(merged("no_descriptor_heap") == "no_descriptor_heap", "not twice")
    check(merged("dxr;no_descriptor_heap") == "dxr;no_descriptor_heap", "';' separator counts")
    check(merged("dxr,no_descriptor_heap,breadcrumbs") == "dxr,no_descriptor_heap,breadcrumbs", "in the middle")
    # a longer flag that contains the name is not the flag
    check(merged("no_descriptor_heap_robustness") == "no_descriptor_heap_robustness,no_descriptor_heap",
          "a longer flag is not no_descriptor_heap")
    check(merged("descriptor_heap") == "descriptor_heap,no_descriptor_heap", "a shorter flag is not it either")

    out = os.path.join(tmp, "run1")
    rc, so, se = sh('. "$T/vkd3d-env.sh"; vkd3d_run_env "$O" && env | grep "^VKD3D_" | sort',
                    {"T": ROOT, "O": out, "VKD3D_CONFIG": "dxr"})
    check(rc == 0, "vkd3d_run_env exit 0 (%s)" % se.strip())
    check("VKD3D_CONFIG=dxr,no_descriptor_heap" in so and "VKD3D_DEBUG=info" in so, "exported: " + so)
    check("VKD3D_LOG_FILE=%s/vkd3d.log" % out in so, "log file in the run folder")
    with open(os.path.join(out, "vkd3d-config.txt")) as f:
        txt = f.read()
    check("vkd3d_config=dxr,no_descriptor_heap\n" in txt and "vkd3d_debug=info\n" in txt, "vkd3d-config.txt: " + txt)
    # VKD3D_DEBUG already set: kept; unset VKD3D_CONFIG: the flag alone
    rc, so, _ = sh('. "$T/vkd3d-env.sh"; vkd3d_run_env "$O"; echo "$VKD3D_CONFIG|$VKD3D_DEBUG"',
                   {"T": ROOT, "O": os.path.join(tmp, "run2"), "VKD3D_DEBUG": "trace"})
    check(so.strip() == "no_descriptor_heap|trace", "unset config, debug kept: " + so)
    # both arms get the same value
    a = sh('. "$T/vkd3d-env.sh"; vkd3d_run_env "$O"; echo "$VKD3D_CONFIG"', {"T": ROOT, "O": os.path.join(tmp, "r0")})[1]
    b = sh('. "$T/vkd3d-env.sh"; vkd3d_run_env "$O"; echo "$VKD3D_CONFIG"', {"T": ROOT, "O": os.path.join(tmp, "r1")})[1]
    check(a == b == "no_descriptor_heap\n", "same value in both arms")
    rc, _, _ = sh('. "$T/vkd3d-env.sh"; vkd3d_run_env', {"T": ROOT})
    check(rc != 0, "no run folder: refused")


def write(tmp, name, text, mode="w"):
    p = os.path.join(tmp, name)
    with open(p, mode) as f:
        f.write(text)
    return p


def test_info(tmp):
    cfg = {"VKD3D_CONFIG": "no_descriptor_heap"}
    rc, kv = info(write(tmp, "heap.log", HEAP_LOG), cfg)
    check(rc == 0 and kv.get("descriptor_path") == "heap", "heap path: %s" % kv)
    check(kv.get("heap_line") == "VK_EXT_descriptor_heap enabled (32 / 16 size, raw uav counter on).", "heap line, no \\r")
    check(kv.get("path_lines") == "1" and kv.get("no_heap_flag") == "yes", "one line, flag yes")
    rc, kv = info(write(tmp, "buf.log", BUF_LOG), cfg)
    check(kv.get("descriptor_path") == "descriptor-buffer" and kv.get("path_lines") == "2", "buffer path: %s" % kv)
    check(kv.get("heap_line") == "none", "no heap line")
    rc, kv = info(write(tmp, "sets.log", SETS_LOG), cfg)
    check(kv.get("descriptor_path") == "descriptor-sets", "sets path: %s" % kv)
    rc, kv = info(write(tmp, "none.log", NONE_LOG), cfg)
    check(kv.get("descriptor_path") == "unknown" and kv.get("path_lines") == "0", "unknown: %s" % kv)
    rc, kv = info(os.path.join(tmp, "missing.log"), cfg)
    check(rc == 0 and kv.get("descriptor_path") == "unknown", "missing log: unknown")
    # heap wins over the other lines (the heap path returns before the others)
    rc, kv = info(write(tmp, "both.log", BUF_LOG + HEAP_LOG), cfg)
    check(kv.get("descriptor_path") == "heap", "heap first: %s" % kv)

    # the flag as vkd3d-proton reads it
    for value, want in (("", "no"), ("dxr", "no"), ("dxr;no_descriptor_heap", "yes"),
                        ("no_descriptor_heap_robustness", "no"), ("a,no_descriptor_heap,b", "yes")):
        rc, kv = info(write(tmp, "h.log", HEAP_LOG), {"VKD3D_CONFIG": value})
        check(kv.get("no_heap_flag") == want and kv.get("vkd3d_config") == value, "flag of %r: %s" % (value, kv))
    rc, kv = info(write(tmp, "h.log", HEAP_LOG), {})
    check(kv.get("vkd3d_config") == "<unset>" and kv.get("no_heap_flag") == "no", "unset: %s" % kv)

    # DLL marker, hash, Proton's version file
    fork = write(tmp, "fork.dll", b"MZ\0\0O2G: plain one-GPU mode (%s)\0\0", "wb")
    stock = write(tmp, "stock.dll", b"MZ\0\0vkd3d-proton\0\0text with O2G: inside\0\0", "wb")
    ver = write(tmp, "version", " 0959f0e4 vkd3d-proton (vkd3d-1.1-5798-g0959f0e49)\nsecond line\n")
    rc, kv = info(write(tmp, "h.log", HEAP_LOG), cfg, fork, ver)
    check(kv.get("dll_kind") == "open2gpu-fork" and len(kv.get("dll_sha256", "")) == 64, "fork dll: %s" % kv)
    check(kv.get("proton_vkd3d") == "0959f0e4 vkd3d-proton (vkd3d-1.1-5798-g0959f0e49)", "version: %s" % kv)
    rc, kv = info(write(tmp, "h.log", HEAP_LOG), cfg, stock)
    check(kv.get("dll_kind") == "no-open2gpu-marker" and kv.get("proton_vkd3d") == "unknown", "stock dll: %s" % kv)
    rc, kv = info(write(tmp, "h.log", HEAP_LOG), cfg, os.path.join(tmp, "nope.dll"))
    check(kv.get("dll_kind") == "unknown" and kv.get("dll_sha256") == "unknown", "missing dll")


def compare(tmp, a, b):
    pa = write(tmp, "a.txt", a)
    pb = write(tmp, "b.txt", b)
    rc, out, _ = sh('bash "$T/vkd3d-info.sh" --compare "$A" "$B"', {"T": ROOT, "A": pa, "B": pb})
    return rc, out.strip()


def arm(path, flag="yes"):
    return "vkd3d_config=x\nno_heap_flag=%s\ndescriptor_path=%s\n" % (flag, path)


def test_compare(tmp):
    rc, out = compare(tmp, arm("descriptor-buffer"), arm("descriptor-buffer"))
    check(rc == 0 and "descriptor-buffer" in out, "same buffer path: " + out)
    rc, out = compare(tmp, arm("descriptor-sets"), arm("descriptor-sets"))
    check(rc == 0, "same sets path: " + out)
    rc, out = compare(tmp, arm("descriptor-buffer"), arm("descriptor-sets"))
    check(rc == 1 and "different descriptor paths" in out, "different paths: " + out)
    rc, out = compare(tmp, arm("heap"), arm("heap"))
    check(rc == 1 and "heap path was on" in out, "heap in both: " + out)
    rc, out = compare(tmp, arm("descriptor-buffer", "no"), arm("descriptor-buffer"))
    check(rc == 1 and "not set in both" in out, "flag missing in R0: " + out)
    rc, out = compare(tmp, arm("unknown"), arm("unknown"))
    check(rc == 1 and "VKD3D_DEBUG=info" in out, "unknown: " + out)
    rc, out = compare(tmp, "", arm("descriptor-buffer"))
    check(rc == 1 and "no descriptor_path line" in out, "empty R0: " + out)
    rc, out = compare(tmp, arm("descriptor-buffer"), "")
    check(rc == 1 and "b.txt" in out, "empty R1 named: " + out)
    rc, _, _ = sh('bash "$T/vkd3d-info.sh" --compare "$A"', {"T": ROOT, "A": os.path.join(tmp, "a.txt")})
    check(rc != 0, "--compare needs two files")
    # end to end: two arms through vkd3d-env.sh and vkd3d-info.sh
    for name in ("r0", "r1"):
        d = os.path.join(tmp, "e2e-" + name)
        rc, _, se = sh('. "$T/vkd3d-env.sh" && vkd3d_run_env "$O" && printf "%s" "$LOG" > "$VKD3D_LOG_FILE" && '
                       'bash "$T/vkd3d-info.sh" "$VKD3D_LOG_FILE" > "$O/vkd3d-info.txt"',
                       {"T": ROOT, "O": d, "LOG": BUF_LOG})
        check(rc == 0, "end to end %s: %s" % (name, se))
    rc, out, _ = sh('bash "$T/vkd3d-info.sh" --compare "$A" "$B"',
                    {"T": ROOT, "A": os.path.join(tmp, "e2e-r0", "vkd3d-info.txt"),
                     "B": os.path.join(tmp, "e2e-r1", "vkd3d-info.txt")})
    check(rc == 0 and "descriptor-buffer" in out, "end to end compare: " + out)


def run_all():
    with tempfile.TemporaryDirectory(prefix="o2g-d3d12run-") as tmp:
        test_env(tmp)
        test_info(tmp)
        test_compare(tmp)


# (file, original, mutated): each must make the tests fail
MUTANTS = [
    ("vkd3d-env.sh", "*,no_descriptor_heap,*) printf", "*no_descriptor_heap*) printf"),
    ("vkd3d-env.sh", 't=",${v//;/,},"', 't=",$v,"'),
    ("vkd3d-env.sh", "VKD3D_DEBUG=${VKD3D_DEBUG:-info}", "VKD3D_DEBUG=${VKD3D_DEBUG:-}"),
    ("vkd3d-env.sh", 'VKD3D_LOG_FILE=$out/vkd3d.log', 'VKD3D_LOG_FILE=vkd3d.log'),
    ("vkd3d-info.sh", "if (( heap > 0 )); then path=heap; n=$heap\nelif (( buf > 0 )); then path=descriptor-buffer; n=$buf",
     "if (( buf > 0 )); then path=descriptor-buffer; n=$buf\nelif (( heap > 0 )); then path=heap; n=$heap"),
    ("vkd3d-info.sh", "lines() { tr -d '\\r' < \"$log\" 2>/dev/null; }", "lines() { cat \"$log\" 2>/dev/null; }"),
    ("vkd3d-info.sh", 'case ",${cfg//;/,}," in *,no_descriptor_heap,*)', 'case "$cfg" in *no_descriptor_heap*)'),
    ("vkd3d-info.sh", '[[ -n $bad || $pa != heap ]] ||', '[[ 1 ]] ||'),
    ("vkd3d-info.sh", '[[ -n $bad || $pa == "$pb" ]] ||', '[[ 1 ]] ||'),
    ("vkd3d-info.sh", '[[ -n $bad || ( $fa == yes && $fb == yes ) ]] ||', '[[ -n $bad || $fa == yes || $fb == yes ]] ||'),
    ("vkd3d-info.sh", "elif (( dev > 0 )); then path=descriptor-sets; n=$dev\n", ""),
    ("vkd3d-info.sh", "grep -q '^O2G: '", "grep -q 'O2G'"),
]


def mutants():
    global failed, checks
    survived = 0
    for i, (name, a, b) in enumerate(MUTANTS):
        tmp = tempfile.mkdtemp(prefix="o2g-d3d12run-mut-")
        try:
            for f in ("vkd3d-env.sh", "vkd3d-info.sh"):
                shutil.copy(os.path.join(HERE, f), tmp)
            p = os.path.join(tmp, name)
            with open(p) as f:
                text = f.read()
            if text.count(a) != 1:
                print("mutant %d: text found %d times in %s" % (i, text.count(a), name))
                survived += 1
                continue
            with open(p, "w") as f:
                f.write(text.replace(a, b))
            r = subprocess.run([sys.executable, os.path.abspath(__file__)], env=dict(os.environ, O2G_TEST_D3D12RUN_ROOT=tmp),
                               capture_output=True, text=True, timeout=300)
            if r.returncode == 0:
                print("mutant %d survived: %s: %r -> %r" % (i, name, a, b))
                survived += 1
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
    print("test_vkd3d_info mutants: %d of %d caught" % (len(MUTANTS) - survived, len(MUTANTS)))
    return 1 if survived else 0


def main():
    if "--mutants-only" in sys.argv:
        return mutants()
    run_all()
    print("test_vkd3d_info: %s (%d checks, %d failed)" % ("PASS" if not failed else "FAIL", checks, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
