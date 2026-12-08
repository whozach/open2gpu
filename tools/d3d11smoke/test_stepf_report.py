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


# The fork's logical-owner and counter lines (formats as the fork prints them, docs/logical-owner-mode.md)
LOGICAL_LOG = """info:  O2G: step F detection on (O2G_DETECT=1, logical owners: one GPU, no second device): logging reads of data only the other GPU has
warn:  O2G: step F: GPU0 reads texture2d 1280x720 x1 format 28 mips 1 samples 1, bind 0x8 (3840 KiB) via PS SRV in frame 2; last written on GPU1 in frame 1: AFR reads stale data here
info:  O2G: step F detection summary: 1 resources read on a GPU without their current contents; 118 of 120 frames had such reads; per frame avg 0.983333 reads (max 1), 3.6875 MiB
info:  O2G: step F work per frame: draws 3.000 (indirect 0.000), dispatches 1.000 (indirect 1.000); 120 frames
info:  O2G: step F first cross position: 118 frames, min 0.250, median 0.250, p90 0.250
info:  O2G: step F owners: logical
"""


class StepFReport(unittest.TestCase):
    def test_logical_and_counters(self):
        log = sr.parse_log(LOGICAL_LOG)
        self.assertTrue(log["logical"] and log["detect_on"])
        self.assertEqual(log["work"], {"draws": 3.0, "draws_indirect": 0.0, "dispatches": 1.0,
                                       "dispatches_indirect": 1.0, "frames": 120})
        self.assertEqual(log["cross_position"], {"frames": 118, "min": 0.25, "median": 0.25, "p90": 0.25})
        self.assertIn("logical owners on one GPU", sr.reading(log, None))
        md = sr.markdown({"run": "x", **log, "verify": None, "reading": sr.reading(log, None)})
        self.assertIn("## x (logical owners, one GPU: diagnosis only)", md)
        self.assertIn("- work per frame: 3.000 draws (0.000 indirect), 1.000 dispatches (1.000 indirect), 120 frames", md)
        self.assertIn("first cross position (0 = first draw or dispatch, 1 = last): 118 frames, min 0.250", md)
        # either marker alone labels the run; an AFR log is not labelled
        self.assertTrue(sr.parse_log(PLAIN_LOG + "info:  O2G: step F owners: logical\n")["logical"])
        self.assertTrue(sr.parse_log(LOGICAL_LOG.splitlines()[0])["logical"])
        afr = sr.parse_log(HISTORY_LOG)
        self.assertFalse(afr["logical"])
        self.assertNotIn("logical", sr.reading(afr, None))
        none = sr.parse_log("info:  O2G: step F first cross position: 0 frames, none\r\n")
        self.assertEqual(none["cross_position"], {"frames": 0})
        self.assertIn("no frame had a stale read", sr.markdown({"run": "y", **none, "verify": None, "reading": "-"}))
        for bad in ("O2G: step F first cross position: 5 frames, none",
                    "O2G: step F work per frame: draws 3 (indirect 0), dispatches 1; 9 frames"):
            got = sr.parse_log(bad)
            self.assertIsNone(got["work"])
            self.assertIsNone(got["cross_position"])

    def test_verify_with_work_columns(self):
        with tempfile.NamedTemporaryFile("w", suffix=".csv", delete=False) as f:
            f.write("frame,owner,hash_gpu0,hash_gpu1,hash_owner,match,cross_count,cross_bytes,draws,draws_indirect,"
                    "dispatches,dispatches_indirect,first_cross_at\n")
            f.write("0,0,a,0,a,1,0,0,3,0,1,1,\n1,1,b,0,b,1,1,4096,3,0,1,1,0.250\n2,0,c,0,c,1,1,4096,3,0,1,1,0.750\n")
        try:
            v = sr.parse_verify(f.name)
            self.assertEqual((v["frames_with"], v["first_cross_frames"], v["first_cross_median"]), (2, 2, 0.25))
        finally:
            os.unlink(f.name)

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
