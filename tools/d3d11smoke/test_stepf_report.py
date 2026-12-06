#!/usr/bin/env python3
"""CPU tests of stepf-report.py (run: python3 -I tools/d3d11smoke/test_stepf_report.py).
The log lines below are copied from a real O2G_DETECT=1 run of d3d11smoke --history.
SPDX-License-Identifier: MIT
"""
import importlib.util
import os
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("stepf_report", os.path.join(HERE, "stepf-report.py"))
sr = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sr)

HISTORY_LOG = """info:  O2G: step F detection on (O2G_DETECT=1): logging reads of data only the other GPU has
warn:  O2G: step F: GPU0 reads texture2d 1280x720 x1 format 28 mips 1 samples 1, bind 0x8 (3840 KiB) via PS SRV in frame 2; last written on GPU1 in frame 1: AFR reads stale data here
info:  O2G: step F detection summary: 1 resources read on a GPU without their current contents; 118 of 120 frames had such reads; per frame avg 0.983333 reads (max 1), 3.6875 MiB
"""
PLAIN_LOG = """info:  O2G: step F detection on (O2G_DETECT=1): logging reads of data only the other GPU has
info:  O2G: step F detection summary: 0 resources read on a GPU without their current contents; 0 of 120 frames had such reads; per frame avg 0 reads (max 0), 0 MiB
"""
BUFFER_LINE = ("warn:  O2G: step F: GPU1 reads buffer 65536 bytes, bind 0x80, misc 0x20 (64 KiB) via CS UAV "
               "in frame 7; last written on GPU0 in frame 4: AFR reads stale data here")


class StepFReport(unittest.TestCase):
    def test_history(self):
        log = sr.parse_log(HISTORY_LOG)
        self.assertTrue(log["detect_on"])
        self.assertEqual(len(log["crosses"]), 1)
        c = log["crosses"][0]
        self.assertEqual((c["gpu"], c["writer"], c["frame"], c["written_frame"], c["frame_distance"]), (0, 1, 2, 1, 1))
        self.assertEqual((c["kind"], c["size"], c["format"], c["bind"], c["kib"], c["via"]),
                         ("texture2d", "1280x720", "R8G8B8A8_UNORM", "SRV", 3840, "PS SRV"))
        s = log["summary"]
        self.assertEqual((s["resources"], s["frames_with"], s["frames"], s["max_reads"]), (1, 118, 120, 1))
        self.assertAlmostEqual(s["mib_per_frame"], 3.6875)
        self.assertIn("history-style", sr.reading(log, None))

    def test_plain(self):
        log = sr.parse_log(PLAIN_LOG)
        self.assertEqual(log["crosses"], [])
        self.assertEqual(log["summary"]["resources"], 0)
        self.assertIn("AFR-safe", sr.reading(log, None))

    def test_buffer_and_no_output(self):
        c = sr.parse_log(BUFFER_LINE)["crosses"][0]
        self.assertEqual((c["kind"], c["size"], c["bind"], c["frame_distance"], c["gpu"]), ("buffer", "65536 bytes", "UAV", 3, 1))
        empty = sr.parse_log("info:  DXVK: v3.2\n")
        self.assertIn("no step F output", sr.reading(empty, None))
        cut = sr.parse_log(HISTORY_LOG.splitlines()[0] + "\n")
        self.assertIn("no summary line", sr.reading(cut, None))

    def test_run_folder_with_verify(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "afr", "run"))
            with open(os.path.join(d, "afr", "run", "d3d11smoke_d3d11.log"), "w") as f:
                f.write(HISTORY_LOG)
            with open(os.path.join(d, "afr", "verify.csv"), "w") as f:
                f.write("frame,owner,hash_gpu0,hash_gpu1,hash_owner,match,cross_count,cross_bytes\n")
                f.write("0,0,a,a,a,1,0,0\n1,1,b,b,b,1,0,0\n2,0,c,c,c,1,1,3932160\n3,1,d,d,d,1,1,3932160\n")
            r = sr.report(d)
            self.assertTrue(r["has_output"])
            self.assertEqual((r["verify"]["frames"], r["verify"]["frames_with"], r["verify"]["first_frame_with"]), (4, 2, 2))
            self.assertIn("note: verify CSV counts 2", r["reading"])
            md = sr.markdown(r)
            self.assertIn("| 0 | 1 | 2 (1) | texture2d | 1280x720 | R8G8B8A8_UNORM | SRV | 3840 | PS SRV |", md)
            self.assertEqual(sr.main([d]), 0)

    def test_old_verify_without_columns(self):
        with tempfile.NamedTemporaryFile("w", suffix=".csv", delete=False) as f:
            f.write("frame,owner,hash_gpu0,hash_gpu1,hash_owner,match\n0,0,a,a,a,1\n")
        try:
            self.assertIsNone(sr.parse_verify(f.name))
        finally:
            os.unlink(f.name)


if __name__ == "__main__":
    unittest.main(verbosity=1)
