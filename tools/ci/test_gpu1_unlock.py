#!/usr/bin/env python3
"""The unlock of the second GPU, for the bench's Python side (CPU only, made-up sysfs tree, no NVML):
removing the GPU1_IN_VM / GPU1_VM_ONLY marker brings the two-GPU mode back, its presence refuses it,
and the one-GPU mode keeps working. Also checks which files the bench's and the app's sysfs reader reads
of GPU1 once the markers are gone: its port's only, GPU1's own only with O2G_GPU1_DEV_FILES=1
(docs/gpu1-unlock-impact.md, section 2).

The shell runners have their own flip tests (tools/layerprobe/run_stage_test.sh,
tools/linktest/run_copyin_test.sh, tools/afrtest/test_runners.py), the layer gate its own
(layer/tests/layer_steps_test.cpp, testRealTwinGate) and the app its own (tools/app/test/test_gpu1_vm.py).

Usage: python3 tools/ci/test_gpu1_unlock.py      (O2G_UNLOCK_SHOW=1 prints the GPU1 files read)
SPDX-License-Identifier: MIT
"""
import builtins
from contextlib import contextmanager
import os
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "tools" / "bench"))
sys.path.insert(0, str(ROOT / "tools" / "app" / "test"))
sys.dont_write_bytecode = True
from o2gbench import guard, sysfs  # noqa: E402
import fakegpu  # noqa: E402

GPU0, GPU1 = fakegpu.SYSFS_GPUS[0][0], fakegpu.SYSFS_GPUS[1][0]
GPU1_PORT = fakegpu.SYSFS_GPUS[1][1]


@contextmanager
def opened_files():
    """Every path opened for reading while inside: a list of str."""
    seen, real = [], builtins.open

    def wrap(path, *a, **k):
        if isinstance(path, (str, bytes, os.PathLike)):
            seen.append(os.path.realpath(os.fsdecode(path)))
        return real(path, *a, **k)
    builtins.open = wrap
    try:
        yield seen
    finally:
        builtins.open = real


def of_gpu1(paths):
    """GPU1's own files, and its port's link and AER files (the port's vendor/class, read by every bus scan
    for NVIDIA display devices, are kept by the kernel and say nothing of GPU1)."""
    return sorted({p for p in paths if GPU1 in p or (os.path.basename(os.path.dirname(p)) == GPU1_PORT
                   and os.path.basename(p).startswith(("current_link", "max_link", "aer_")))})


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.testing = Path(self.tmp.name) / "testing"
        (self.testing / "tools").mkdir(parents=True)
        self.guard = self.testing / "tools" / "gpu-guard.sh"
        self.guard.write_text("#!/bin/sh\nexit 0\n")
        self.guard.chmod(0o755)
        self.sys_pci, _ = fakegpu.make_sysfs(Path(self.tmp.name) / "sys")
        for k in ("O2G_GPU_STOP_FILE", "O2G_GPU_STOP", "O2G_GPU1_IN_VM_FILE"):
            old = os.environ.pop(k, None)
            if old is not None:
                self.addCleanup(os.environ.__setitem__, k, old)


class TestBenchGuardFlip(Base):
    """o2gbench.guard.check_stop: the bench's run, selftest and run-afr-compare.sh start nothing while it raises."""

    def test_gpu1_in_vm_refuses_and_its_removal_allows(self):
        vm = self.testing / "GPU1_IN_VM"
        guard.check_stop(str(self.guard))                      # no marker: allowed
        vm.write_text("vm\n")
        with self.assertRaisesRegex(guard.GuardError, "GPU1_IN_VM is set"):
            guard.check_stop(str(self.guard))
        vm.unlink()
        guard.check_stop(str(self.guard))                      # removed: allowed again, nothing remembered

    def test_gpu1_vm_only_refuses_and_its_removal_allows(self):
        if not hasattr(guard, "vm_files"):
            self.skipTest("this bench does not know GPU1_VM_ONLY yet (the app/bench change that adds it is "
                          "not on this branch): see docs/gpu1-unlock-impact.md")
        vm_only = self.testing / "GPU1_VM_ONLY"
        vm_only.write_text("vm only\n")
        with self.assertRaises(guard.GuardError):
            guard.check_stop(str(self.guard))
        vm_only.unlink()
        guard.check_stop(str(self.guard))

    def test_stop_file_still_refuses_after_the_unlock(self):
        (self.testing / "GPU_STOP").write_text("x\n")
        with self.assertRaisesRegex(guard.GuardError, "GPU_STOP is set"):
            guard.check_stop(str(self.guard))


class TestBenchSysfsFlip(Base):
    """o2gbench.sysfs.SysfsGpus: GPU0 alone while a marker is set (first_only, what the bench and the app ask
    for then), both GPUs once it is gone; the one-GPU mode reads no file of GPU1."""

    def test_one_gpu_mode_reads_nothing_of_gpu1(self):
        with opened_files() as seen:
            s = sysfs.SysfsGpus(self.sys_pci, first_only=True)
            self.assertEqual(s.count(), 1)
            self.assertEqual(s.pci(0), GPU0)
            s.link_max(0)
            s.sample(0)
        self.assertEqual(of_gpu1(seen), [], "one-GPU mode read a file of GPU1 or of its port")

    def test_after_the_unlock_both_gpus_are_listed(self):
        s = sysfs.SysfsGpus(self.sys_pci)
        self.assertEqual(s.count(), 2)
        self.assertEqual([s.pci(0), s.pci(1)], [GPU0, GPU1])

    def _gpu1_reads(self, **kw):
        s = sysfs.SysfsGpus(self.sys_pci, **kw)
        with opened_files() as seen:
            s.link_max(1)
            s.sample(1)
        names = {(os.path.basename(os.path.dirname(p)), os.path.basename(p)) for p in of_gpu1(seen)}
        if os.environ.get("O2G_UNLOCK_SHOW"):
            for n in sorted(names):
                print("reads", "/".join(n), kw)
        return names

    def test_what_the_reader_reads_of_gpu1_after_the_unlock(self):
        """With the markers gone the bench's and the app's sysfs reader reads the files of GPU1's PORT only
        (its link at most once per LINK_EVERY_S, its AER counters): no file of GPU1 itself."""
        os.environ.pop("O2G_GPU1_DEV_FILES", None)
        names = self._gpu1_reads()
        self.assertTrue(names, "nothing of GPU1's port was read")
        self.assertEqual({d for d, _ in names}, {GPU1_PORT}, f"a file of GPU1 itself was read: {sorted(names)}")
        self.assertIn((GPU1_PORT, "current_link_speed"), names)
        self.assertIn((GPU1_PORT, "current_link_width"), names)
        self.assertIn((GPU1_PORT, "aer_dev_fatal"), names)
        # O2G_GPU1_DEV_FILES=0 or any value but 1: the same
        os.environ["O2G_GPU1_DEV_FILES"] = "0"
        self.addCleanup(os.environ.pop, "O2G_GPU1_DEV_FILES", None)
        self.assertEqual({d for d, _ in self._gpu1_reads()}, {GPU1_PORT})
        # the GPU0-only reader of the same tree reads none of them
        with opened_files() as seen0:
            s0 = sysfs.SysfsGpus(self.sys_pci, first_only=True)
            s0.sample(0)
        self.assertEqual(of_gpu1(seen0), [])

    def test_gpu1_own_files_only_when_asked(self):
        """O2G_GPU1_DEV_FILES=1 (or gpu1_dev=True) brings back GPU1's own max_link_* and aer_dev_correctable."""
        os.environ["O2G_GPU1_DEV_FILES"] = "1"
        self.addCleanup(os.environ.pop, "O2G_GPU1_DEV_FILES", None)
        names = self._gpu1_reads()
        for f in ("max_link_speed", "max_link_width", "aer_dev_correctable"):
            self.assertIn((GPU1, f), names)
        os.environ.pop("O2G_GPU1_DEV_FILES")
        self.assertIn((GPU1, "max_link_speed"), self._gpu1_reads(gpu1_dev=True))
        self.assertNotIn(GPU1, {d for d, _ in self._gpu1_reads(gpu1_dev=False)})

if __name__ == "__main__":
    unittest.main(verbosity=2)
