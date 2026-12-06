"""Unit tests with fixed inputs. Run: python3 -m unittest discover -s tests -t .   (from tools/bench)"""
import argparse
import csv
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

from o2gbench import cli, frames, nvml, stats  # noqa: E402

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


if __name__ == "__main__":
    unittest.main()


class FakeNvml:
    """Stands in for NVML so the guard tests never touch a GPU or the driver."""
    made = 0
    pcie_source = ["counter", "counter"]

    def __init__(self):
        FakeNvml.made += 1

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
        root = os.path.join(self.dir, "sys")
        port = os.path.join(root, "0000:00:1d.0")
        for n, (speed, width) in enumerate([("32.0 GT/s PCIe", "16"), ("16.0 GT/s PCIe", "4")]):
            d = os.path.join(port, f"0000:0{n + 1}:00.0")
            os.makedirs(d)
            files = {"vendor": "0x10de", "class": "0x030000", "current_link_speed": speed,
                     "current_link_width": width, "max_link_speed": speed, "max_link_width": width,
                     "aer_dev_correctable": "RxErr 0\nTOTAL_ERR_COR 2"}
            for k, v in files.items():
                with open(os.path.join(d, k), "w") as f:
                    f.write(v + "\n")
            link = os.path.join(root, os.path.basename(d))
            os.symlink(d, link)
        with open(os.path.join(port, "aer_dev_correctable"), "w") as f:
            f.write("TOTAL_ERR_COR 5\n")
        audio = os.path.join(root, "0000:01:00.1")           # the card's audio function is not a GPU
        os.makedirs(audio)
        for k, v in {"vendor": "0x10de", "class": "0x040300"}.items():
            with open(os.path.join(audio, k), "w") as f:
                f.write(v)
        return root

    def test_no_nvml_never_loads_nvml(self):
        from o2gbench import cli, sysfs
        root = self.fake_sysfs()
        real = sysfs.SysfsGpus
        sysfs.SysfsGpus = lambda: real(root)
        cli.gpu_processes = lambda n: self.fail("process list must not run with --no-nvml")
        os.environ["O2G_PROC_LIST"] = "1"
        try:
            rundir, s = self.run_cli(["--no-guard", "--no-nvml", "--hz", "20"], cmd=("sleep", "0.4"))
        finally:
            sysfs.SysfsGpus = real
            os.environ.pop("O2G_PROC_LIST")
        self.assertEqual(FakeNvml.made, 0)
        self.assertEqual(s["run"]["gpu_data"], "sysfs")
        self.assertTrue(any("NOT MEASURED" in n for n in s["notes"]))
        self.assertEqual(sorted(s["gpus"]), ["0", "1"])
        g1 = s["gpus"]["1"]
        self.assertIsNone(g1["util_avg"])
        self.assertIsNone(g1["power_avg_w"])
        self.assertIsNone(g1["pcie_tx_avg_mbs"])
        self.assertEqual(g1["pcie_link_modal"], "Gen4 x4")
        self.assertIn("util", g1["not_measured"])
        with open(os.path.join(rundir, "gpu.csv")) as f:
            rows = list(csv.DictReader(f))
        self.assertTrue(rows)
        self.assertEqual({r["aer_cor_dev"] for r in rows}, {"2"})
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

    def test_run_default_gpu1_interval_is_5s(self):
        rundir, s = self.run_cli(["--no-guard"])
        self.assertEqual(s["run"]["gpu1_interval_ms"], 5000)
        self.assertEqual(s["run"]["gpu_data"], "nvml")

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
