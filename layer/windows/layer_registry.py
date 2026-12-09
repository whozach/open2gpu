#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Register Open2GPU's implicit Vulkan layer on Windows (or remove it). Dry run unless --apply.

On Windows the Vulkan loader finds implicit layers through the registry, not through folders
(Khronos Vulkan-Loader, docs/LoaderLayerInterface.md, "Windows Layer Discovery"):

  64-bit apps:                 <hive>\\SOFTWARE\\Khronos\\Vulkan\\ImplicitLayers
  32-bit apps on 64-bit Windows: <hive>\\SOFTWARE\\WOW6432Node\\Khronos\\Vulkan\\ImplicitLayers

with <hive> HKEY_LOCAL_MACHINE (--scope machine, needs administrator rights) or HKEY_CURRENT_USER
(--scope user, the default; the loader skips HKCU for programs that run elevated). Each value's NAME
is the absolute path of a layer manifest (.json) and its DATA a DWORD 0 (0 = load it).

Layout this script expects and writes (one folder per bitness, each with its own manifest):

  <dir>\\64\\VkLayer_open2gpu_afr.dll   <dir>\\64\\VkLayer_open2gpu_afr.json  (library_arch "64")
  <dir>\\32\\VkLayer_open2gpu_afr.dll   <dir>\\32\\VkLayer_open2gpu_afr.json  (library_arch "32")

The manifests are made from the Linux manifest (layer/VkLayer_open2gpu_afr.json) with three changes:
file_format_version 1.2.1 (the first with library_arch), library_path ".\\<dll>" (relative to the
manifest; a bare file name would be searched on the system path instead) and library_arch. The layer
stays off unless a process has OPEN2GPU_AFR=1 (enable_environment), as on Linux.

  layer_registry.py install   --dir <absolute Windows folder> [--scope user|machine] [--arch 64|32|both]
                              [--dll VkLayer_open2gpu_afr.dll] [--apply]
  layer_registry.py uninstall --dir <folder> [--scope ...] [--arch ...] [--apply]
  layer_registry.py show                                    (read-only: Open2GPU entries in all four keys)

Without --apply nothing is written: the plan is printed (manifest text, every registry value it
would set or delete). With --apply it writes, on Windows only (exit 3 elsewhere). uninstall deletes
only the values this install made (its own manifest paths) and the manifests it wrote; it never
deletes a key, another program's value, or the DLLs. Exit: 0 done/planned, 2 bad arguments or a
missing DLL (nothing written), 3 not Windows or a registry error.
Standard library only (Python 3.11+), so the Windows app's own Python can run it.
"""
import argparse
import json
import ntpath
import os
import re
import sys

LAYER_NAME = "VK_LAYER_OPEN2GPU_afr"
MANIFEST = "VkLayer_open2gpu_afr.json"
DEFAULT_DLL = "VkLayer_open2gpu_afr.dll"
KEY_64 = r"SOFTWARE\Khronos\Vulkan\ImplicitLayers"
KEY_32 = r"SOFTWARE\WOW6432Node\Khronos\Vulkan\ImplicitLayers"
ABS_WIN_DIR = re.compile(r"(?:[A-Za-z]:[\\/]|\\\\[^\\/]+[\\/][^\\/]+)")
HIVES = {"user": "HKEY_CURRENT_USER", "machine": "HKEY_LOCAL_MACHINE"}
LINUX_MANIFEST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "VkLayer_open2gpu_afr.json")


def windows_manifest(arch, dll, source=LINUX_MANIFEST):
    """The Windows manifest for one bitness, from the Linux one (same name, switches, version)."""
    with open(source, encoding="utf-8") as f:
        m = json.load(f)
    layer = dict(m["layer"])
    if layer.get("name") != LAYER_NAME or "disable_environment" not in layer:
        raise ValueError(f"{source}: not the Open2GPU layer manifest")
    layer["library_path"] = ".\\" + dll
    layer["library_arch"] = arch
    out = {"file_format_version": "1.2.1", "layer": {}}
    for k in ("name", "type", "library_path", "library_arch", "api_version", "implementation_version",
              "description", "functions", "enable_environment", "disable_environment"):
        if k in layer:
            out["layer"][k] = layer[k]
    return json.dumps(out, indent=2) + "\n"


def plan(cmd, folder, scope, archs, dll):
    """Everything an install or uninstall would do, as a list of steps (nothing is done here)."""
    hive = HIVES[scope]
    steps = []
    for arch in archs:
        sub = ntpath.join(folder, arch)
        manifest = ntpath.join(sub, MANIFEST)
        key = KEY_64 if arch == "64" else KEY_32
        if cmd == "install":
            steps.append({"op": "need", "path": ntpath.join(sub, dll)})
            steps.append({"op": "write", "path": manifest, "text": windows_manifest(arch, dll)})
            steps.append({"op": "set", "hive": hive, "key": key, "name": manifest, "data": 0})
        else:
            steps.append({"op": "delete", "hive": hive, "key": key, "name": manifest})
            steps.append({"op": "remove", "path": manifest})
    return steps


def describe(step):
    if step["op"] == "need":
        return f"CHECK  {step['path']} exists"
    if step["op"] == "write":
        return f"WRITE  {step['path']}\n" + "".join("         | " + l + "\n" for l in step["text"].splitlines()).rstrip("\n")
    if step["op"] == "set":
        return f"SET    {step['hive']}\\{step['key']}\n         value \"{step['name']}\" = REG_DWORD 0x00000000"
    if step["op"] == "delete":
        return f"DELETE {step['hive']}\\{step['key']}\n         value \"{step['name']}\" (only this value; the key stays)"
    return f"REMOVE {step['path']} (the manifest this script wrote; the DLL stays)"


class RealFiles:
    def exists(self, p):
        return os.path.isfile(p)

    def write(self, p, text):
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8", newline="\r\n") as f:
            f.write(text)

    def remove(self, p):
        if os.path.isfile(p):
            os.remove(p)


def apply_plan(steps, reg, files):
    """The ONLY place that writes (registry values and manifest files). Called only with --apply."""
    for s in steps:
        if s["op"] == "need" and not files.exists(s["path"]):
            print(f"REFUSED: {s['path']} is missing; nothing written.")
            return 2
    for s in steps:
        if s["op"] == "write":
            files.write(s["path"], s["text"])
        elif s["op"] == "remove":
            files.remove(s["path"])
        elif s["op"] in ("set", "delete"):
            hive = getattr(reg, s["hive"])
            access = reg.KEY_SET_VALUE | reg.KEY_WOW64_64KEY   # the named key itself, never redirected
            if s["op"] == "set":
                k = reg.CreateKeyEx(hive, s["key"], 0, access)
                try:
                    reg.SetValueEx(k, s["name"], 0, reg.REG_DWORD, s["data"])
                finally:
                    reg.CloseKey(k)
            else:
                try:
                    k = reg.OpenKeyEx(hive, s["key"], 0, access)
                except FileNotFoundError:
                    continue
                try:
                    reg.DeleteValue(k, s["name"])
                except FileNotFoundError:
                    pass
                finally:
                    reg.CloseKey(k)
        print("done:  " + describe(s).splitlines()[0])
    return 0


def show(reg):
    """Read-only: every value in the four keys whose manifest path names the Open2GPU layer."""
    found = 0
    for hive_name in HIVES.values():
        for key in (KEY_64, KEY_32):
            try:
                k = reg.OpenKeyEx(getattr(reg, hive_name), key, 0, reg.KEY_READ | reg.KEY_WOW64_64KEY)
            except FileNotFoundError:
                continue
            try:
                i = 0
                while True:
                    try:
                        name, data, _ = reg.EnumValue(k, i)
                    except OSError:
                        break
                    if MANIFEST.lower() in name.lower():
                        print(f"{hive_name}\\{key}\n  \"{name}\" = {data} ({'loaded' if data == 0 else 'off'})")
                        found += 1
                    i += 1
            finally:
                reg.CloseKey(k)
    print(f"{found} Open2GPU layer entries")
    return 0


def parse(argv):
    p = argparse.ArgumentParser(prog="layer_registry.py", description="Open2GPU implicit layer registry (dry run unless --apply)")
    p.add_argument("cmd", choices=("install", "uninstall", "show"))
    p.add_argument("--dir", help=r"absolute Windows folder with 64\ and 32\ (e.g. C:\Program Files\Open2GPU\layer)")
    p.add_argument("--scope", choices=tuple(HIVES), default="user")
    p.add_argument("--arch", choices=("64", "32", "both"), default="both")
    p.add_argument("--dll", default=DEFAULT_DLL)
    p.add_argument("--apply", action="store_true", help="really write (Windows only); without it only the plan is printed")
    return p.parse_args(argv)


def main(argv=None, reg=None, files=None):
    args = parse(sys.argv[1:] if argv is None else argv)
    if reg is None and (args.apply or args.cmd == "show"):
        if sys.platform != "win32":
            print("REFUSED: the registry exists on Windows only; nothing written. Without --apply this prints the plan.")
            return 3
        import winreg as reg  # noqa: PLC0415  (Windows only)
    if args.cmd == "show":
        return show(reg)
    folder = args.dir or ""
    # C:\... or \\server\share\... only; not C:x, \x or \\server (ntpath.isabs differs between Python versions)
    if not ABS_WIN_DIR.match(folder):
        print(f"REFUSED: --dir must be an absolute Windows path with a drive or share (got {folder!r}); nothing written.")
        return 2
    if ntpath.basename(args.dll) != args.dll or not args.dll.lower().endswith(".dll"):
        print(f"REFUSED: --dll must be a file name ending in .dll (got {args.dll!r}); nothing written.")
        return 2
    folder = ntpath.normpath(folder)
    archs = ["64", "32"] if args.arch == "both" else [args.arch]
    steps = plan(args.cmd, folder, args.scope, archs, args.dll)
    if not args.apply:
        print(f"DRY RUN ({args.cmd}, scope {args.scope}, arch {args.arch}): nothing is written. Add --apply to do this:")
        for s in steps:
            print(describe(s))
        if args.scope == "user":
            print("note: the loader ignores HKEY_CURRENT_USER for programs that run as administrator.")
        return 0
    try:
        return apply_plan(steps, reg, files or RealFiles())
    except OSError as e:
        print(f"ERROR: {e}; stopped (steps listed as done above were done).")
        return 3


if __name__ == "__main__":
    sys.exit(main())
