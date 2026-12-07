# SPDX-License-Identifier: MIT
"""The fake NVML library (core/link/tests/fake_nvml.cpp) for the Python tests of the NVML policy
(docs/nvml-policy.md): built here with the system C++ compiler, loaded through ctypes. It answers for
made-up devices and counts every call that reaches each one, so a test can prove that no call reached a GPU
it must not ask. No GPU, no driver: the real libnvidia-ml is never loaded (the code under test gets the
fake's path through $O2G_NVML_LIBRARY)."""
import ctypes
import os
import shutil
import subprocess
from pathlib import Path

SOURCE = Path(__file__).resolve().parents[3] / "core" / "link" / "tests" / "fake_nvml.cpp"


def build(folder):
    """Compile the fake into `folder`; (path, "") or (None, why not)."""
    cxx = os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if not cxx:
        return None, "no C++ compiler"
    if not SOURCE.exists():
        return None, f"no {SOURCE.name}"
    out = Path(folder) / "libo2g_fake_nvml.so"
    r = subprocess.run([cxx, "-std=c++17", "-shared", "-fPIC", "-O0", "-o", str(out), str(SOURCE)],
                       capture_output=True, text=True, timeout=120)
    if r.returncode != 0:
        return None, f"compile failed: {r.stderr[-300:]}"
    return str(out), ""


def bus_id(pci):
    """'0000:07:00.0' -> NVML's '00000000:07:00.0'."""
    return "0000" + pci


class FakeNvmlLib:
    """Test control of the loaded fake (the same library object the code under test loads)."""

    def __init__(self, path):
        self.lib = ctypes.CDLL(path)
        self.lib.o2gFakeNvmlCalls.restype = ctypes.c_uint
        self.lib.o2gFakeNvmlCalls.argtypes = [ctypes.c_char_p]
        self.lib.o2gFakeNvmlInitCalls.restype = ctypes.c_uint

    def reset(self):
        self.lib.o2gFakeNvmlReset()

    def add(self, pci, gen=4, width=4):
        self.lib.o2gFakeNvmlSet(bus_id(pci).encode(), gen, width, gen, width, 0)

    def calls(self, pci):
        return self.lib.o2gFakeNvmlCalls(bus_id(pci).encode())

    def init_calls(self):
        return self.lib.o2gFakeNvmlInitCalls()
