# SPDX-License-Identifier: MIT
"""Unit tests with fixed inputs. Run: python3 -m unittest discover -s tests -t .   (from tools/bench)"""
import argparse
import csv
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

from o2gbench import cli, frames, nvml, report, stats  # noqa: E402

DATA = os.path.join(HERE, "data")
T0 = 5_000_000_000


def d(name):
    return os.path.join(DATA, name)


class Percentiles(unittest.TestCase):
    def test_pct_linear(self):
        s = [1, 2, 3, 4, 5]
        self.assertEqual(stats.pct(s, 50), 3)
        self.assertAlmostEqual(stats.pct(s, 95), 4.8)
        self.assertEqual(stats.pct(s, 0), 1)
        self.assertEqual(stats.pct(s, 100), 5)

    def test_low_fps_uses_slowest_fraction(self):
        s = sorted([10.0] * 98 + [20.0, 30.0])
        self.assertAlmostEqual(stats.low_fps(s, 0.01), 1000 / 30)   # slowest 1 of 100
        self.assertAlmostEqual(stats.low_fps(s, 0.02), 1000 / 25)   # mean of 20 and 30
        self.assertAlmostEqual(stats.low_fps(s, 0.001), 1000 / 30)  # at least one interval


class FrameStats(unittest.TestCase):
    def test_spikes(self):
        st = stats.frame_stats([10.0] * 98 + [20.0, 30.0])
        self.assertEqual(st["frames"], 101)
        self.assertAlmostEqual(st["avg_fps"], 100 / 1.03)
        self.assertEqual(st["p50_ms"], 10.0)
        self.assertAlmostEqual(st["p99_ms"], 20.1)
        self.assertAlmostEqual(st["fps_1pct_low"], 1000 / 30)
        self.assertEqual(st["runts"], 0)
        self.assertEqual(st["slow_frames"], 2)
        self.assertAlmostEqual(st["stutter_ratio"], 0.02)

    def test_afr_microstutter(self):
        # classic bad AFR pacing: frames arrive in pairs (4 ms, 16 ms, 4 ms, ...)
        st = stats.frame_stats([4.0, 16.0] * 50, [0, 1] * 50 + [0])
        self.assertAlmostEqual(st["avg_fps"], 100.0)
        self.assertAlmostEqual(st["p50_ms"], 10.0)
        self.assertEqual(st["runts"], 50)
        self.assertAlmostEqual(st["stutter_ratio"], 1.0)
        self.assertAlmostEqual(st["interval_cv"], 0.6)
        self.assertEqual(st["frames_per_gpu"], {"0": 51, "1": 50})
        self.assertEqual(st["same_gpu_repeats"], 0)

    def test_even_pacing(self):
        st = stats.frame_stats([5.0] * 200, [0, 1, 1, 0] * 50 + [0])
        self.assertAlmostEqual(st["interval_cv"], 0.0)
        self.assertEqual(st["runts"], 0)
        self.assertEqual(st["same_gpu_repeats"], 100)  # 0,1,1,0 pattern repeats a GPU every other frame

    def test_too_few(self):
        self.assertIn("error", stats.frame_stats([5.0]))


class Readers(unittest.TestCase):
    def test_metrics_csv_sorted_and_extra_columns(self):
        f = frames.read_frames(d("metrics_frames.csv"))
        self.assertEqual(f.source, "o2g")
        self.assertTrue(f.absolute)
        self.assertEqual(len(f), 101)
        self.assertEqual(f.present_ns[0], T0)
        self.assertEqual(f.present_ns, sorted(f.present_ns))
        iv = f.intervals_ms()
        self.assertAlmostEqual(sum(iv), 1030.0)
        self.assertEqual(max(iv), 30.0)

    def test_gpuload_csv(self):
        f = frames.read_frames(d("gpuload_frames.csv"), gpu=1)
        self.assertEqual(f.source, "gpuload")
        self.assertFalse(f.absolute)
        self.assertEqual(f.intervals_ms(), [5.0, 5.0, 5.0, 10.0])
        self.assertEqual(set(f.gpu), {1})

    def test_mangohud_log(self):
        f = frames.read_frames(d("mangohud_log.csv"))
        self.assertEqual(f.source, "mangohud")
        self.assertEqual(f.intervals_ms(), [16.0, 16.0, 17.0, 15.0, 32.0])
        self.assertEqual(set(f.gpu), {-1})

    def test_plain(self):
        f = frames.read_frames(d("plain_ms.txt"))
        self.assertEqual(f.source, "plain")
        self.assertEqual(f.intervals_ms(), [8.0, 8.0, 8.0, 16.0])

    def test_skip_and_window(self):
        f = frames.read_frames(d("metrics_frames.csv"))
        w = f.window(T0 + 500_000_000, None)
        self.assertEqual(w.present_ns[0], T0 + 500_000_000)
        g = frames.read_frames(d("gpuload_frames.csv")).skip_seconds(0.009)
        self.assertEqual(g.intervals_ms(), [5.0, 10.0])

    def test_write_roundtrip(self):
        import tempfile
        f = frames.read_frames(d("mangohud_log.csv"))
        with tempfile.TemporaryDirectory() as t:
            p = os.path.join(t, "frames.csv")
            f.write_metrics_csv(p)
            g = frames.read_frames(p)
        self.assertEqual(g.source, "o2g")
        self.assertEqual(g.intervals_ms(), f.intervals_ms())


class GpuStats(unittest.TestCase):
    def rows(self):
        with open(d("gpu_samples.csv"), newline="") as f:
            return list(csv.DictReader(f))

    def test_per_gpu(self):
        g = stats.gpu_stats(self.rows())
        self.assertEqual(set(g), {"0", "1"})
        g0, g1 = g["0"], g["1"]
        self.assertEqual(g0["samples"], 11)
        self.assertAlmostEqual(g0["sample_hz"], 10.0)
        self.assertEqual(g0["util_avg"], 50)
        self.assertAlmostEqual(g0["pcie_tx_avg_mbs"], 1.0)
        self.assertAlmostEqual(g0["pcie_rx_avg_mbs"], 2.0)
        self.assertEqual(g0["pcie_link_modal"], "Gen5 x16")
        self.assertAlmostEqual(g0["power_avg_w"], 100.0)
        self.assertAlmostEqual(g1["util_avg"], 600 / 11)
        self.assertAlmostEqual(g1["pcie_rx_avg_mbs"], 4.0 * 5 / 11)
        self.assertEqual(g1["pcie_link_modal"], "Gen4 x4")
        self.assertEqual(g1["pcie_link_seen"], {"Gen1 x4": 1, "Gen4 x4": 10})
        self.assertIsNone(g1["power_avg_w"])

    def test_window(self):
        g = stats.gpu_stats(self.rows(), T0 + 100_000_000, T0 + 500_000_000)
        self.assertEqual(g["0"]["samples"], 5)
        self.assertEqual(g["1"]["pcie_link_seen"], {"Gen4 x4": 4})  # GPU1 rows are 1 us later, so t=0.5 s falls outside


class Compare(unittest.TestCase):
    base = {"label": "a", "avg_fps": 100.0, "fps_1pct_low": 80.0, "p99_ms": 12.0, "driver": "1",
            "config": {"resolution": "2560x1440", "scene": "s"}}

    def test_speedup(self):
        c = stats.compare(self.base, {"label": "b", "avg_fps": 175.0, "fps_1pct_low": 60.0, "p99_ms": 15.0,
                                      "driver": "1", "config": {"resolution": "2560x1440", "scene": "s"}})
        self.assertAlmostEqual(c["speedup"], 1.75)
        self.assertEqual(c["verdict"], "faster")
        rows = {r["metric"]: r for r in c["rows"]}
        self.assertAlmostEqual(rows["fps_1pct_low"]["change_pct"], -25.0)
        self.assertAlmostEqual(rows["p99_ms"]["change_pct"], 25.0)
        self.assertEqual(c["warnings"], [])

    def test_noise_and_warnings(self):
        c = stats.compare(self.base, {"avg_fps": 102.0, "driver": "2", "config": {"resolution": "1920x1080"}})
        self.assertEqual(c["verdict"], "within noise (< 3%)")
        self.assertEqual(len(c["warnings"]), 2)
        self.assertEqual(stats.compare(self.base, {"avg_fps": 90.0, "driver": "1"})["verdict"], "slower")


class ResultsTable(unittest.TestCase):
    def test_speedups(self):
        from o2gbench import report
        def s(label, mode, gpus, fps):
            return {"label": label, "avg_fps": fps, "driver": "1", "config": {"mode": mode, "gpus": gpus, "scene": "x"},
                    "gpus": {"0": {"util_avg": 50.0}, "1": {"util_avg": 99.0}}}
        t = report.results_table([s("gpu1", "single", [1], 80.0), s("gpu0", "single", [0], 60.0),
                                  s("afr", "afr", [0, 1], 140.0)])
        rows = [r for r in t.splitlines() if r.startswith("| ")][1:]
        self.assertIn("| 1.75x | 1.75x |", rows[2])   # AFR vs base (GPU1) and vs best single (also GPU1)
        self.assertIn("| 0.75x | 0.75x |", rows[1])
        self.assertIn("vs best 1-GPU (gpu1)", t)


class Helpers(unittest.TestCase):
    def test_pci(self):
        self.assertEqual(nvml.normalize_pci("00000000:07:00.0"), "0000:07:00.0")
        self.assertEqual(nvml.dri_prime_value("0000:07:00.0"), "pci-0000_07_00_0")

    def test_counter_rate_with_wrap(self):
        # 1 MiB in 0.1 s = 10240 KB/s, also across the 32-bit wrap
        self.assertEqual(nvml.counter_rate_kbs((1000, 0), (1000 + 1048576, 100_000), 32), 10240)
        self.assertEqual(nvml.counter_rate_kbs(((1 << 32) - 524288, 0), (524288, 100_000), 32), 10240)
        self.assertIsNone(nvml.counter_rate_kbs(None, (1, 1), 32))
        self.assertIsNone(nvml.counter_rate_kbs((1, 5), (2, 5), 32))

    def test_placeholders(self):
        ph = {"RUNDIR": "/r", "APPDIR": "/r/app", "FRAMES": "/r/app/frames.csv", "GPUIDX": "1", "PCI": "0000:07:00.0"}
        self.assertEqual(cli.fill("--out={APPDIR}", ph), "--out=/r/app")
        self.assertEqual(cli.fill("{FRAMES}", ph), "/r/app/frames.csv")
        self.assertEqual(cli.fill("{OTHER}", ph), "{OTHER}")

    def test_redact(self):
        home = os.path.expanduser("~")
        self.assertEqual(cli.redact(home + "/x run"), "~/x run")


class Summary(unittest.TestCase):
    def test_build_summary(self):
        with open(d("gpu_samples.csv"), newline="") as f:
            rows = list(csv.DictReader(f))
        fr = frames.read_frames(d("metrics_frames.csv"))
        meta = {"t_idle_ns": T0 - 1, "t_start_ns": T0, "t_end_ns": T0 + 1_100_000_000,
                "gpu_info": {"0": {"name": "g"}, "1": {"name": "g"}}, "pinned": None, "driver": "1",
                "gpu_processes": [{"gpu": 1, "name": "llama.cpp-server", "used_mib": 13000.0}]}
        ap = argparse.ArgumentParser()
        cli.add_run_opts(ap)
        a = ap.parse_args(["--scene", "fixture", "--resolution", "1x1"])
        s = cli.build_summary("t", "/nonexistent", rows, fr, meta, a)
        for k in ("avg_fps", "p50_ms", "p95_ms", "p99_ms", "fps_1pct_low", "fps_0p1pct_low", "stutter_ratio",
                  "interval_cv", "runts", "config", "driver", "gpus"):
            self.assertIn(k, s)
        self.assertEqual(s["config"]["mode"], "afr")
        self.assertEqual(s["config"]["gpus"], [0, 1])
        for k in ("util_avg", "pcie_tx_avg_mbs", "pcie_rx_avg_mbs"):
            self.assertIn(k, s["gpus"]["0"])
        # GPU window follows the frames (T0 .. T0+1.03 s): 11 samples per GPU
        self.assertEqual(s["gpus"]["0"]["samples"], 11)
        self.assertTrue(any("llama.cpp-server" in n for n in s["notes"]))
        self.assertNotIn("simulated", s)

    def test_simulated_run_is_marked(self):
        """A command that wrote a simulated run (o2g_simrun: SIMULATED file or "simulated": true in its
        summary.json) gives a summary marked simulated, in the JSON, the text and the table."""
        import tempfile
        with tempfile.TemporaryDirectory() as t:
            self.assertFalse(cli.simulated_app(t))
            with open(os.path.join(t, "summary.json"), "w") as f:
                f.write('{"simulated": false}')
            self.assertFalse(cli.simulated_app(t))
            with open(os.path.join(t, "summary.json"), "w") as f:
                f.write('{"simulated": true}')
            self.assertTrue(cli.simulated_app(t))
            os.remove(os.path.join(t, "summary.json"))
            open(os.path.join(t, "SIMULATED"), "w").close()
            self.assertTrue(cli.simulated_app(t))
        fr = frames.read_frames(d("metrics_frames.csv"))
        meta = {"t_idle_ns": T0 - 1, "t_start_ns": T0, "t_end_ns": T0 + 1_100_000_000,
                "gpu_info": {"0": {"name": "g"}, "1": {"name": "g"}}, "pinned": None, "driver": "1", "simulated": True}
        ap = argparse.ArgumentParser()
        cli.add_run_opts(ap)
        s = cli.build_summary("sim", "/nonexistent", [], fr, meta, ap.parse_args([]))
        self.assertIs(s["simulated"], True)
        self.assertEqual(s["notes"][0], cli.SIMULATED_NOTE)
        self.assertTrue(s["driver"].startswith("SIMULATED"))
        self.assertTrue(report.summary_text(s).startswith("SIMULATED"))
        self.assertIn("sim (SIMULATED)", report.results_table([s]))


if __name__ == "__main__":
    unittest.main()


class FakeNvml:
    """Stands in for NVML so the guard tests never touch a GPU or the driver."""
    made = 0
    pcie_source = ["counter", "none"]
    last_kw = {}

    def __init__(self, **kw):
        FakeNvml.made += 1
        FakeNvml.last_kw = kw
        self.gpu1 = bool(kw.get("gpu1_nvml"))

    def has_nvml(self, i): return i == 0 or self.gpu1
    def nvml_calls(self): return {"0": 1, "1": 1 if self.gpu1 else 0, "system": 1}

    def count(self): return 2
    def mem(self, i): return {"total_mib": 16000, "free_mib": 15000, "used_mib": 1000}
    def link_max(self, i): return (4, 16)
    def name(self, i): return "fake"
    def pci(self, i): return f"0000:0{i}:00.0"
    def driver_version(self): return "fake"

    def sample(self, i):
        import time as _t
        return {"t_ns": _t.monotonic_ns(), "gpu": i, "util_pct": 0, "mem_used_mib": 1000.0, "pcie_tx_kbs": 0,
                "pcie_rx_kbs": 0, "pcie_gen": 1, "pcie_width": 16, "power_w": 10.0, "clk_gr_mhz": 0, "temp_c": 30}


class GuardHook(unittest.TestCase):
    def setUp(self):
        import tempfile
        from o2gbench import cli, nvml
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        self._saved = (nvml.Nvml, cli.gpu_processes, os.environ.pop("O2G_GPU_GUARD", None))
        nvml.Nvml = FakeNvml
        cli.gpu_processes = lambda n: []
        FakeNvml.made = 0
        self._stopf = os.environ.get("O2G_GPU_STOP_FILE")
        os.environ["O2G_GPU_STOP_FILE"] = os.path.join(self.dir, "GPU_STOP")

    def tearDown(self):
        from o2gbench import cli, nvml
        nvml.Nvml, cli.gpu_processes, env = self._saved
        if env is not None:
            os.environ["O2G_GPU_GUARD"] = env
        if self._stopf is None:
            os.environ.pop("O2G_GPU_STOP_FILE", None)
        else:
            os.environ["O2G_GPU_STOP_FILE"] = self._stopf
        self.tmp.cleanup()

    def guard(self, pre_rc, post_rc):
        p = os.path.join(self.dir, "guard.sh")
        with open(p, "w") as f:
            f.write(f'#!/bin/sh\necho "$1" >> "$2/guard.calls"\n[ "$1" = pre ] && exit {pre_rc}\nexit {post_rc}\n')
        os.chmod(p, 0o755)
        return p

    def run_cli(self, extra, cmd=("true",)):
        import argparse
        from o2gbench import cli
        ap = argparse.ArgumentParser()
        cli.add_run_opts(ap)
        ap.add_argument("command", nargs=argparse.REMAINDER)
        a = ap.parse_args(["--out", os.path.join(self.dir, "run"), "--idle-seconds", "0", "--frames", "none"]
                          + extra + ["--"] + list(cmd))
        return cli.cmd_run(a, quiet=True)

    def test_stop_file_refuses_before_anything(self):
        from o2gbench import guard
        open(os.environ["O2G_GPU_STOP_FILE"], "w").close()
        for extra in (["--guard", self.guard(0, 0)], ["--no-guard"]):
            with self.assertRaises(guard.GuardError):
                self.run_cli(extra)
        self.assertEqual(FakeNvml.made, 0)
        self.assertFalse(os.path.exists(os.path.join(self.dir, "run", "guard.calls")))

    def test_gpu1_in_vm_refuses_before_anything(self):
        from o2gbench import guard
        vm = os.path.join(self.dir, "GPU1_IN_VM")
        os.environ["O2G_GPU1_IN_VM_FILE"] = vm
        self.addCleanup(os.environ.pop, "O2G_GPU1_IN_VM_FILE", None)
        self.run_cli(["--no-guard"])                                 # without the file: runs
        made = FakeNvml.made
        open(vm, "w").close()
        for extra in (["--guard", self.guard(0, 0)], ["--no-guard"]):
            with self.assertRaisesRegex(guard.GuardError, "GPU1_IN_VM is set"):
                self.run_cli(extra)
        self.assertEqual(FakeNvml.made, made)
        self.assertFalse(os.path.exists(os.path.join(self.dir, "run", "guard.calls")))

    def test_gpu1_in_vm_file_next_to_stop_file(self):
        from o2gbench import guard
        os.environ.pop("O2G_GPU_STOP_FILE")
        os.environ.pop("O2G_GPU1_IN_VM_FILE", None)
        self.assertEqual(guard.vm_file("/x/testing/tools/g.sh"), "/x/testing/GPU1_IN_VM")
        self.assertEqual(guard.vm_files("/x/testing/tools/g.sh"), ["/x/testing/GPU1_IN_VM", "/x/testing/GPU1_VM_ONLY"])
        self.assertFalse(guard.gpu1_in_vm("/x/testing/tools/g.sh"))

    def test_gpu1_vm_only_refuses_the_same(self):
        from o2gbench import guard
        only = os.path.join(self.dir, "GPU1_VM_ONLY")
        os.environ["O2G_GPU1_IN_VM_FILE"] = os.path.join(self.dir, "GPU1_IN_VM")
        self.addCleanup(os.environ.pop, "O2G_GPU1_IN_VM_FILE", None)
        made = FakeNvml.made
        open(only, "w").close()
        self.assertTrue(guard.gpu1_in_vm())
        for extra in (["--guard", self.guard(0, 0)], ["--no-guard"]):
            with self.assertRaisesRegex(guard.GuardError, "GPU1_VM_ONLY is set"):
                self.run_cli(extra)
        self.assertEqual(FakeNvml.made, made)
        self.assertFalse(os.path.exists(os.path.join(self.dir, "run", "guard.calls")))

    def test_stop_file_next_to_guard_folder(self):
        from o2gbench import guard
        os.environ.pop("O2G_GPU_STOP_FILE")
        self.assertEqual(guard.stop_file("/x/testing/tools/g.sh"), "/x/testing/GPU_STOP")

    def test_proc_list_off_by_default(self):
        from o2gbench import cli
        cli.gpu_processes = self._saved[1]           # the real one: must not start nvidia-smi
        calls = []
        real = cli._run_bounded
        cli._run_bounded = lambda *a, **k: calls.append(a) or ""
        try:
            os.environ.pop("O2G_PROC_LIST", None)
            rundir, s = self.run_cli(["--no-guard"])
        finally:
            cli._run_bounded = real
        self.assertEqual(calls, [])
        self.assertTrue(any("process list: off" in n for n in s["notes"]))

    def test_no_guard_refuses(self):
        from o2gbench import guard
        with self.assertRaises(guard.GuardError):
            self.run_cli([])
        self.assertEqual(FakeNvml.made, 0)

    def test_pre_refusal_stops_before_nvml(self):
        from o2gbench import guard
        with self.assertRaises(guard.GuardError):
            self.run_cli(["--guard", self.guard(1, 0)])
        self.assertEqual(FakeNvml.made, 0)

    def test_post_stop_is_recorded(self):
        rundir, s = self.run_cli(["--guard", self.guard(0, 3)])
        self.assertEqual(s["run"]["guard_pre_rc"], 0)
        self.assertEqual(s["run"]["guard_post_rc"], 3)
        self.assertIn("guard rc=3", s["notes"])
        with open(os.path.join(rundir, "guard.calls")) as f:
            self.assertEqual(f.read().split(), ["pre", "post"])

    def test_env_guard_and_explicit_none(self):
        os.environ["O2G_GPU_GUARD"] = self.guard(0, 0)
        _, s = self.run_cli([])
        self.assertEqual(s["run"]["guard_post_rc"], 0)
        os.environ.pop("O2G_GPU_GUARD")
        _, s = self.run_cli(["--no-guard"])
        self.assertIsNone(s["run"]["guard"])
        self.assertIn("guard: none (--no-guard)", s["notes"])


class GpuSampling(GuardHook):
    """--no-nvml and --gpu1-interval-ms, with a fake sysfs tree and a fake NVML (no GPU, no driver)."""

    def fake_sysfs(self):
        return fake_sysfs(self.dir)
        audio = os.path.join(root, "0000:01:00.1")           # the card's audio function is not a GPU
        os.makedirs(audio)
        for k, v in {"vendor": "0x10de", "class": "0x040300"}.items():
            with open(os.path.join(audio, k), "w") as f:
                f.write(v)
        return root

    def test_no_nvml_never_loads_nvml(self):
        from o2gbench import cli
        root = self.fake_sysfs()
        cli.gpu_processes = lambda n: self.fail("process list must not run with --no-nvml")
        os.environ["O2G_PROC_LIST"] = "1"
        os.environ["O2G_SYS_PCI"] = root
        try:
            rundir, s = self.run_cli(["--no-guard", "--no-nvml", "--hz", "20"], cmd=("sleep", "0.4"))
        finally:
            os.environ.pop("O2G_PROC_LIST")
            os.environ.pop("O2G_SYS_PCI")
        self.assertEqual(FakeNvml.made, 0)
        self.assertEqual(s["run"]["gpu_data"], "sysfs")
        self.assertTrue(any("NOT MEASURED" in n for n in s["notes"]))
        self.assertEqual(sorted(s["gpus"]), ["0", "1"])
        g1 = s["gpus"]["1"]
        self.assertIsNone(g1["util_avg"])
        self.assertIsNone(g1["power_avg_w"])
        self.assertIsNone(g1["pcie_tx_avg_mbs"])
        self.assertEqual(g1["pcie_link_modal"], "Gen4 x4")             # the port's link, not the GPU's own
        self.assertEqual(s["gpus"]["0"]["pcie_link_max"], "Gen5 x16")
        self.assertIn("util", g1["not_measured"])
        with open(os.path.join(rundir, "gpu.csv")) as f:
            rows = list(csv.DictReader(f))
        self.assertTrue(rows)
        self.assertEqual({r["aer_cor_dev"] for r in rows if r["gpu"] == "0"}, {"2"})
        self.assertEqual({r["aer_cor_dev"] for r in rows if r["gpu"] == "1"}, {""})   # GPU1's own file: not read
        self.assertEqual({r["aer_cor_port"] for r in rows}, {"5"})

    def test_no_nvml_refuses_mangohud(self):
        with self.assertRaises(SystemExit):
            self.run_cli(["--no-guard", "--no-nvml", "--frames", "mangohud"])
        self.assertEqual(FakeNvml.made, 0)

    def test_gpu1_interval_limits_gpu1_samples(self):
        from o2gbench import nvml
        smp = nvml.Sampler(FakeNvml(), hz=50, nice=0, other_period_s=0.25)
        smp.start()
        import time as _t
        _t.sleep(0.6)
        smp.stop()
        rows = smp.sorted_rows()
        n0 = sum(1 for r in rows if r["gpu"] == 0)
        n1 = sum(1 for r in rows if r["gpu"] == 1)
        self.assertGreater(n0, 15)
        self.assertLessEqual(n1, 3)                    # first sample at start, then every 0.25 s

    def test_run_default_no_nvml_for_gpu1(self):
        rundir, s = self.run_cli(["--no-guard"], cmd=("sleep", "0.3"))
        self.assertEqual(s["run"]["gpu1_interval_ms"], 0)
        self.assertEqual(s["run"]["nvml_min_interval_ms"], 5000)
        self.assertEqual(s["run"]["gpu_data"], "nvml")
        self.assertEqual(s["run"]["gpu_nvml"], {"0": True, "1": False})
        self.assertFalse(FakeNvml.last_kw.get("gpu1_nvml"))
        self.assertIn("util", s["gpus"]["1"]["not_measured"])
        self.assertNotIn("not_measured", s["gpus"]["0"])
        self.assertTrue(any(n.startswith("GPU1: util/VRAM/power NOT MEASURED") for n in s["notes"]))

    def test_gpu1_interval_below_minimum_refused_before_nvml(self):
        for extra in (["--gpu1-interval-ms", "1000"], ["--gpu1-interval-ms", "4999"], ["--gpu1-interval-ms", "-5"]):
            with self.assertRaises(SystemExit) as e:
                self.run_cli(["--no-guard"] + extra)
            self.assertIn("below the minimum", str(e.exception))
        self.assertEqual(FakeNvml.made, 0)
        rundir, s = self.run_cli(["--no-guard", "--gpu1-interval-ms", "2000", "--nvml-min-ms", "2000"])
        self.assertTrue(FakeNvml.last_kw.get("gpu1_nvml"))      # a cleared shorter rate, given explicitly
        self.assertEqual(s["run"]["gpu1_interval_ms"], 2000)

    def test_stop_env_alias(self):
        from o2gbench import guard
        os.environ.pop("O2G_GPU_STOP_FILE")
        os.environ["O2G_GPU_STOP"] = os.path.join(self.dir, "STOPX")
        open(os.environ["O2G_GPU_STOP"], "w").close()
        try:
            with self.assertRaises(guard.GuardError):
                self.run_cli(["--no-guard", "--no-nvml"])
        finally:
            os.environ.pop("O2G_GPU_STOP")
        self.assertEqual(FakeNvml.made, 0)


class ProcListSwitch(unittest.TestCase):
    def test_off_by_default_on_with_proc_list_and_bench_procs_0_wins(self):
        from o2gbench import cli
        saved = {k: os.environ.pop(k, None) for k in ("O2G_PROC_LIST", "O2G_BENCH_PROCS")}
        try:
            self.assertFalse(cli.proc_list_enabled())
            os.environ["O2G_PROC_LIST"] = "1"
            self.assertTrue(cli.proc_list_enabled())
            os.environ["O2G_BENCH_PROCS"] = "0"
            self.assertFalse(cli.proc_list_enabled())
            self.assertEqual(cli.gpu_processes(None), [])      # returns before any nvidia-smi call
        finally:
            for k, v in saved.items():
                os.environ.pop(k, None)
                if v is not None:
                    os.environ[k] = v


GPU0_PCI, GPU1_PCI = "0000:01:00.0", "0000:07:00.0"


def fake_sysfs(base):
    """A made-up /sys/bus/pci/devices: GPU0 below port 0000:00:01.1 (Gen5 x16), GPU1 below port 0000:00:1d.0
    (Gen4 x4), and GPU0's audio function. The GPUs' own current_link_* say Gen1 x1: the link state must come
    from the port above. Returns the bus folder (for O2G_SYS_PCI)."""
    root = os.path.join(base, "sys")
    devroot = os.path.join(base, "devices", "pci0000:00")
    os.makedirs(root, exist_ok=True)
    for pci, port_pci, (speed, width) in ((GPU0_PCI, "0000:00:01.1", ("32.0 GT/s PCIe", "16")),
                                           (GPU1_PCI, "0000:00:1d.0", ("16.0 GT/s PCIe", "4"))):
        port = os.path.join(devroot, port_pci)
        d = os.path.join(port, pci)
        os.makedirs(d)
        files = {"vendor": "0x10de", "class": "0x030000", "current_link_speed": "2.5 GT/s PCIe",
                 "current_link_width": "1", "max_link_speed": "32.0 GT/s PCIe", "max_link_width": "16",
                 "aer_dev_correctable": "RxErr 0\nTOTAL_ERR_COR 2"}
        for k, v in files.items():
            with open(os.path.join(d, k), "w") as f:
                f.write(v + "\n")
        for k, v in {"current_link_speed": speed, "current_link_width": width, "max_link_speed": speed,
                     "max_link_width": width, "aer_dev_correctable": "TOTAL_ERR_COR 5"}.items():
            with open(os.path.join(port, k), "w") as f:
                f.write(v + "\n")
        os.symlink(d, os.path.join(root, pci))
    audio = os.path.join(devroot, "0000:00:01.1", "0000:01:00.1")   # the card's audio function is not a GPU
    os.makedirs(audio)
    for k, v in {"vendor": "0x10de", "class": "0x040300"}.items():
        with open(os.path.join(audio, k), "w") as f:
            f.write(v)
    os.symlink(audio, os.path.join(root, "0000:01:00.1"))
    return root


class SysfsLink(unittest.TestCase):
    """The link state from the port above the GPU, at most once a second (no NVML, no GPU)."""

    def test_port_link_cached_max(self):
        import tempfile
        from o2gbench import sysfs
        with tempfile.TemporaryDirectory() as d:
            root = fake_sysfs(d)
            t = [100.0]
            g = sysfs.SysfsGpus(root, clock=lambda: t[0])
            self.assertEqual([g.pci(i) for i in range(g.count())], [GPU0_PCI, GPU1_PCI])
            self.assertEqual(g.link_now(1), (4, 4))                  # the port's Gen4 x4, not the GPU's Gen1 x1
            self.assertEqual(g.link_max(0), (5, 16))
            self.assertEqual(g.link_max(1), (4, 4))                  # GPU1: the port's alone (its own files unread)
            self.assertEqual(g.link_reads, 1)
            port1 = os.path.dirname(os.path.realpath(os.path.join(root, GPU1_PCI)))
            with open(os.path.join(port1, "current_link_speed"), "w") as f:
                f.write("2.5 GT/s PCIe\n")
            for _ in range(50):                                      # a 10 Hz caller within one second
                t[0] += 0.019
                self.assertEqual(g.sample(1)["pcie_gen"], 4)
            self.assertEqual(g.link_reads, 1)
            t[0] += 0.1
            self.assertEqual(g.sample(1)["pcie_gen"], 1)
            self.assertEqual(g.link_reads, 2)
            os.remove(os.path.join(os.path.realpath(os.path.join(root, GPU1_PCI)), "max_link_speed"))
            self.assertEqual(g.link_max(1), (4, 4))                  # read once, kept
            g2 = sysfs.SysfsGpus(os.path.join(d, "none"))
            self.assertEqual(g2.count(), 0)


    def test_first_only_reads_no_file_of_gpu1(self):
        import builtins
        import tempfile
        from o2gbench import sysfs
        with tempfile.TemporaryDirectory() as d:
            root = fake_sysfs(d)
            seen = []
            real_open = builtins.open

            def spy(path, *a, **k):
                seen.append(os.fsdecode(path))
                return real_open(path, *a, **k)
            builtins.open = spy
            try:
                for first_only in (False, True):
                    del seen[:]
                    g = sysfs.SysfsGpus(root, first_only=first_only)
                    for i in range(g.count()):
                        g.pci(i), g.link_max(i), g.sample(i)
                    gpu1 = [p for p in seen if GPU1_PCI in p or "0000:00:1d.0" in p]
                    if first_only:
                        self.assertEqual([g.pci(i) for i in range(g.count())], [GPU0_PCI])
                        self.assertEqual(gpu1, [])
                    else:
                        self.assertEqual(g.count(), 2)
                        self.assertTrue(gpu1)                        # the control: the same code reads them
            finally:
                builtins.open = real_open

    def test_gpu1_port_only_unless_asked(self):
        """GPU1's own files (max_link_*, aer_dev_correctable: reads of the GPU itself) are not read by default,
        only the port's; finding it reads vendor and class alone. $O2G_GPU1_DEV_FILES=1 (or gpu1_dev=True)
        brings back its own files. GPU0's own files are read either way."""
        import builtins
        import tempfile
        from o2gbench import sysfs
        with tempfile.TemporaryDirectory() as d:
            root = fake_sysfs(d)
            dev1 = os.path.realpath(os.path.join(root, GPU1_PCI))
            dev0 = os.path.realpath(os.path.join(root, GPU0_PCI))
            seen = []
            real_open = builtins.open

            def spy(path, *a, **k):
                seen.append(os.path.realpath(os.fsdecode(path)))
                return real_open(path, *a, **k)
            env = os.environ.pop("O2G_GPU1_DEV_FILES", None)
            builtins.open = spy
            try:
                for how, make in (("default", lambda: sysfs.SysfsGpus(root)),
                                  ("env", lambda: (os.environ.__setitem__("O2G_GPU1_DEV_FILES", "1"),
                                                   sysfs.SysfsGpus(root))[1]),
                                  ("arg", lambda: sysfs.SysfsGpus(root, gpu1_dev=True))):
                    with self.subTest(how):
                        os.environ.pop("O2G_GPU1_DEV_FILES", None)
                        del seen[:]
                        g = make()
                        rows = [(g.link_max(i), g.sample(i)) for i in range(g.count())]
                        own1 = sorted({os.path.basename(f) for f in seen if f.startswith(dev1 + os.sep)})
                        own0 = {os.path.basename(f) for f in seen if f.startswith(dev0 + os.sep)}
                        self.assertIn("max_link_speed", own0)
                        self.assertIn("aer_dev_correctable", own0)
                        self.assertEqual(rows[0][1]["aer_cor_dev"], 2)
                        self.assertEqual(rows[1][1]["aer_cor_port"], 5)       # the port's: read either way
                        self.assertEqual(rows[1][0], (4, 4))
                        if how == "default":
                            self.assertFalse(g.own_files(1))
                            self.assertEqual(own1, ["class", "vendor"])
                            self.assertIsNone(rows[1][1]["aer_cor_dev"])
                        else:
                            self.assertTrue(g.own_files(1))
                            self.assertIn("max_link_speed", own1)
                            self.assertEqual(rows[1][1]["aer_cor_dev"], 2)
            finally:
                builtins.open = real_open
                os.environ.pop("O2G_GPU1_DEV_FILES", None)
                if env is not None:
                    os.environ["O2G_GPU1_DEV_FILES"] = env


class SelftestGpuRun(unittest.TestCase):
    """selftest's real GPU run is made only when asked, with the GPU named, and never on a GPU that is not
    there (a one-card PC has no GPU1). No GPU: only the argument check runs."""

    def check(self, afrtest=None, gpu=None, count=2):
        import argparse
        from o2gbench import selftest
        return selftest.check_gpu_run(argparse.Namespace(afrtest=afrtest, gpu=gpu), count=count)

    def test_only_when_asked(self):
        from o2gbench import selftest
        self.assertIsNone(self.check())                          # nothing asked: no GPU run, a built afrtest
        self.assertFalse(hasattr(selftest, "find_afrtest"))      # in build/ is never picked up by itself
        self.assertEqual(self.check("/x/afrtest", "1"), "/x/afrtest")
        self.assertEqual(self.check("/x/afrtest", "0", count=1), "/x/afrtest")

    def test_refused(self):
        for kw, why in ((dict(afrtest="/x/afrtest"), "name the GPU"),
                        (dict(gpu="1"), "needs --afrtest"),
                        (dict(afrtest="/x/afrtest", gpu="2"), "must be 0 or 1"),
                        (dict(afrtest="/x/afrtest", gpu="1", count=1), "no GPU1 on this PC"),
                        (dict(afrtest="/x/afrtest", gpu="0", count=0), "no GPU0 on this PC")):
            with self.subTest(**{k: str(v) for k, v in kw.items()}):
                with self.assertRaises(SystemExit) as e:
                    self.check(**kw)
                self.assertIn(why, str(e.exception))

    def test_cli_has_no_default_gpu(self):
        from o2gbench import cli
        import inspect
        src = inspect.getsource(cli)
        self.assertNotIn('t.add_argument("--gpu", default=', src)


class SeriesRunnerGpu1InVm(unittest.TestCase):
    """run-afr-compare.sh starts nothing while GPU1_IN_VM exists (exit 6), with a fake afrtest that records
    each start; a control run without the file does start it. No GPU: the fake only writes a file."""

    def run_series(self, d, env_extra):
        import subprocess
        fake = os.path.join(d, "afrtest")
        with open(fake, "w") as f:
            f.write('#!/bin/sh\necho "$@" >> "%s/started"\nexit 1\n' % d)
        os.chmod(fake, 0o755)
        env = {k: v for k, v in os.environ.items() if not k.startswith("O2G_")}
        sys_pci = os.path.join(d, "fake", "sys")
        if not os.path.isdir(sys_pci):
            fake_sysfs(os.path.join(d, "fake"))
        env.update(GPU_SAMPLING="none", O2G_SYS_PCI=sys_pci, **env_extra)          # no real sysfs
        script = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "run-afr-compare.sh")
        return subprocess.run(["bash", script, "--afrtest", fake, "--no-guard", "--force", "--gap-seconds", "0",
                               "--frames", "2", "--warmup", "1", "--steps", "1", "--runs", "gpu1",
                               "--out", os.path.join(d, "out")],
                              env=env, capture_output=True, text=True, timeout=120)

    def test_refused_while_the_file_exists(self):
        import tempfile
        for with_stop_file, name in ((True, "GPU1_IN_VM"), (False, "GPU1_IN_VM"), (True, "GPU1_VM_ONLY"),
                                     (False, "GPU1_VM_ONLY")):
            with self.subTest(next_to_gpu_stop=with_stop_file, file=name), tempfile.TemporaryDirectory() as d:
                vm = os.path.join(d, name)
                extra = {"O2G_GPU_STOP_FILE": os.path.join(d, "GPU_STOP")} if with_stop_file \
                    else {"O2G_GPU1_IN_VM_FILE": os.path.join(d, "GPU1_IN_VM")}
                open(vm, "w").close()
                r = self.run_series(d, extra)
                self.assertEqual(r.returncode, 6, r.stdout + r.stderr)
                self.assertIn(name + " is set", r.stderr)
                self.assertFalse(os.path.exists(os.path.join(d, "started")))
                os.remove(vm)                                         # the control: the same call starts it
                self.run_series(d, extra)
                self.assertTrue(os.path.exists(os.path.join(d, "started")))

class NvmlPolicy(unittest.TestCase):
    """docs/nvml-policy.md with the fake NVML library (core/link/tests/fake_nvml.cpp, compiled here): a
    default run, `o2g-bench gpus` and the Nvml wrapper make no NVML call to GPU1; asked for, GPU1 gets NVML
    at the allowed interval; a shorter interval is refused before NVML loads. The real libnvidia-ml is never
    loaded ($O2G_NVML_LIBRARY names the fake)."""

    @classmethod
    def setUpClass(cls):
        import tempfile
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import fake_nvml_lib
        cls.tmp = tempfile.TemporaryDirectory()
        path, why = fake_nvml_lib.build(cls.tmp.name)
        if not path:
            raise unittest.SkipTest(f"fake NVML not built: {why}")
        cls.fake_path = path
        cls.fake = fake_nvml_lib.FakeNvmlLib(path)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def setUp(self):
        import tempfile
        self.d = tempfile.TemporaryDirectory()
        self.addCleanup(self.d.cleanup)
        self.root = fake_sysfs(self.d.name)
        self.saved = {k: os.environ.get(k) for k in ("O2G_SYS_PCI", "O2G_NVML_LIBRARY", "O2G_GPU_STOP_FILE",
                                                       "O2G_GPU_GUARD", "O2G_PROC_LIST",
                                                       "O2G_GPU1_IN_VM_FILE")}
        os.environ.update({"O2G_SYS_PCI": self.root, "O2G_NVML_LIBRARY": self.fake_path,
                           "O2G_GPU_STOP_FILE": os.path.join(self.d.name, "GPU_STOP")})
        os.environ.pop("O2G_GPU_GUARD", None)
        os.environ.pop("O2G_PROC_LIST", None)
        os.environ["O2G_GPU1_IN_VM_FILE"] = os.path.join(self.d.name, "GPU1_IN_VM")
        self.fake.reset()
        self.fake.add(GPU0_PCI, 5, 16)
        self.fake.add(GPU1_PCI, 4, 4)

    def tearDown(self):
        for k, v in self.saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v

    def run_cli(self, extra, cmd=("sleep", "0.5")):
        import argparse
        ap = argparse.ArgumentParser()
        cli.add_run_opts(ap)
        ap.add_argument("command", nargs=argparse.REMAINDER)
        a = ap.parse_args(["--out", os.path.join(self.d.name, "run"), "--idle-seconds", "0.2", "--frames", "none",
                           "--no-guard"] + extra + ["--"] + list(cmd))
        return cli.cmd_run(a, quiet=True)

    def test_default_run_never_asks_gpu1(self):
        rundir, s = self.run_cli(["--hz", "20"])
        self.assertEqual(self.fake.calls(GPU1_PCI), 0)               # no handle, no query: nothing reached GPU1
        self.assertGreater(self.fake.calls(GPU0_PCI), 10)            # GPU0 sampled at 20 Hz
        self.assertEqual(self.fake.init_calls(), 1)
        self.assertEqual(s["run"]["nvml_calls"]["1"], 0)
        self.assertEqual(s["run"]["nvml_calls"]["0"], self.fake.calls(GPU0_PCI))
        self.assertEqual(s["run"]["pcie_source"], {"0": "window", "1": "none"})
        g1 = s["gpus"]["1"]
        self.assertIsNone(g1["util_avg"])
        self.assertEqual(g1["pcie_link_modal"], "Gen4 x4")          # from the port above GPU1
        self.assertEqual(s["gpus"]["0"]["util_avg"], 40)
        with open(os.path.join(rundir, "gpu.csv")) as f:
            rows = [r for r in csv.DictReader(f) if r["gpu"] == "1"]
        self.assertTrue(rows)
        self.assertEqual({r["util_pct"] for r in rows}, {""})

    def test_gpus_command_never_asks_gpu1(self):
        import contextlib
        import io
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            cli.main(["gpus"])
        self.assertEqual(self.fake.calls(GPU1_PCI), 0)
        self.assertGreater(self.fake.calls(GPU0_PCI), 0)
        self.assertIn("VRAM not measured (no NVML)", buf.getvalue())
        self.assertIn("link Gen4 x4", buf.getvalue())

    def test_wrapper_defaults(self):
        n = nvml.Nvml()
        for i in range(n.count()):                                   # everything a caller asks for each GPU
            n.name(i), n.pci(i), n.mem(i), n.link_max(i), n.sample(i)
        n.driver_version()
        self.assertEqual(self.fake.calls(GPU1_PCI), 0)
        self.assertEqual(n.calls[1], 0)
        self.assertEqual(n.calls[0], self.fake.calls(GPU0_PCI))
        self.assertFalse(n.has_nvml(1))
        self.assertIsNone(n.mem(1))
        self.assertEqual(n.sample(1)["pcie_gen"], 4)

    def test_gpu0_only_wins_over_gpu1_nvml(self):
        n = nvml.Nvml(gpu1_nvml=True, gpu0_only=True)
        self.assertEqual(n.count(), 1)
        for i in range(n.count()):
            n.name(i), n.pci(i), n.mem(i), n.link_max(i), n.sample(i)
        self.assertEqual(self.fake.calls(GPU1_PCI), 0)
        self.assertGreater(self.fake.calls(GPU0_PCI), 0)
        # second layer: even if the sysfs reader listed GPU1, NVML is not asked about it
        from o2gbench import sysfs
        real = sysfs.SysfsGpus
        sysfs.SysfsGpus = lambda root=None, first_only=False, **kw: real(root, **kw)
        try:
            n1 = nvml.Nvml(gpu1_nvml=True, gpu0_only=True)
            self.assertEqual(n1.count(), 2)
            n1.name(1), n1.mem(1), n1.sample(1)
        finally:
            sysfs.SysfsGpus = real
        self.assertEqual(self.fake.calls(GPU1_PCI), 0)
        n2 = nvml.Nvml(gpu1_nvml=True)                               # the control: asked for, GPU1 gets NVML
        n2.mem(1)
        self.assertGreater(self.fake.calls(GPU1_PCI), 0)

    def test_gpus_command_with_gpu1_in_a_vm(self):
        import contextlib
        import io
        open(os.environ["O2G_GPU1_IN_VM_FILE"], "w").close()
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            cli.main(["gpus", "--gpu1-nvml"])
        self.assertEqual(self.fake.calls(GPU1_PCI), 0)
        self.assertGreater(self.fake.calls(GPU0_PCI), 0)
        self.assertIn("GPU1 is handed to a virtual machine", buf.getvalue())
        self.assertNotIn(GPU1_PCI, buf.getvalue())

    def test_refused_interval_loads_nothing(self):
        with self.assertRaises(SystemExit):
            self.run_cli(["--gpu1-interval-ms", "1000"])
        self.assertEqual(self.fake.init_calls(), 0)
        self.assertEqual(self.fake.calls(GPU0_PCI) + self.fake.calls(GPU1_PCI), 0)

    def test_gpu1_when_asked_at_its_interval(self):
        rundir, s = self.run_cli(["--hz", "20", "--gpu1-interval-ms", "5000"], cmd=("sleep", "0.6"))
        c1 = self.fake.calls(GPU1_PCI)
        # the handle lookup, name and memory at the start, then one NVML sample (the sampler's first; the
        # next is due after 5 s): utilisation, memory, power, clock, temperature. No PCIe counter call for
        # GPU1 (not even the probe for them) and no link call (sysfs has the link)
        self.assertEqual(c1, 1 + 2 + 5)
        self.assertEqual(s["run"]["nvml_calls"]["1"], c1)
        self.assertEqual(s["run"]["pcie_source"]["1"], "none")
        self.assertEqual(s["run"]["gpu_nvml"], {"0": True, "1": True})
        self.assertGreater(self.fake.calls(GPU0_PCI), c1)
