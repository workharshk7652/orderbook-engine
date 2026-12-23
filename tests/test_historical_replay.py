import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


engine = sys.argv.pop(1)


class HistoricalReplay(unittest.TestCase):
    def test_historical_and_simulated_paths_are_separate(self):
        rows = ("1,1,1,10,101,1\n2,1,2,7,100,-1\n"
                "3,4,2,4,100,-1\n4,4,99,3,100,-1\n"
                "5,5,0,10,100,-1\n6,6,0,20,100,1\n"
                "7,7,0,0,-1,-1\nmalformed\n")
        history = subprocess.run(
            [engine, "--historical", "/dev/stdin"], input=rows, text=True,
            capture_output=True, check=True, timeout=10,
        )
        self.assertIn("rows=8 processed=3 skipped=3 rejected=1 unsupported=1", history.stdout)
        self.assertIn("applied=3 missing=1 invalid=0 malformed=1 unsupported=1", history.stdout)
        self.assertIn("visible_executions=2 visible_shares=7 hidden_executions=1 crosses=1",
                      history.stdout)
        self.assertIn("orders=2 bid_levels=1 ask_levels=1", history.stdout)
        self.assertNotIn("Total trades", history.stdout)

        simulation = subprocess.run(
            [engine, "/dev/stdin"], input=rows, text=True,
            capture_output=True, check=True, timeout=10,
        )
        self.assertIn("Total trades:  1\n", simulation.stdout)

    def test_simulated_metrics_count_completions_after_warmup(self):
        rows = ("1,1,1,10,100,1\n2,1,2,10,100,-1\n" * 500 +
                "3,1,1,10,100,1\n4,1,1,10,100,-1\nmalformed\n")
        result = subprocess.run(
            [engine, "--metrics", "/dev/stdin"], input=rows, text=True,
            capture_output=True, check=True, timeout=10,
        )
        self.assertIn("processed=1002", result.stdout)
        self.assertIn("Total trades:  500", result.stdout)
        self.assertIn("replay_metrics warmup=1000 completed=2 rejected=1", result.stdout)
        for name in ("submission_to_dequeue", "matching_service", "submission_to_match"):
            self.assertRegex(result.stdout, rf"{name} samples=2 p50_ns=\d+\n")

    def test_short_replay_has_no_latency_samples(self):
        result = subprocess.run(
            [engine, "--metrics", "/dev/stdin"], input="", text=True,
            capture_output=True, check=True, timeout=10,
        )
        self.assertIn("completed=0 rejected=0 elapsed_ns=0", result.stdout)
        self.assertNotIn("events_per_sec", result.stdout)
        self.assertNotIn("submission_to_match samples=", result.stdout)

    def compare(self, messages, snapshots):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "orderbook.csv"
            path.write_text(snapshots)
            return subprocess.run(
                [engine, "--historical", "/dev/stdin", "--snapshots", path],
                input=messages, text=True, capture_output=True, timeout=5,
            )

    def test_snapshots_follow_physical_rows_after_updates(self):
        messages = ("1,1,1,10,100,1\nbad\n1,1,2,20,110,-1\n"
                    "1,2,2,5,110,-1\n1,4,1,10,100,1\n1,3,2,15,110,-1\n")
        snapshots = ("9999999999,0,100,10\r\n200,1,50,5\n110,20,100,10\n"
                     "110,15,100,10\n110,15,-9999999999,0\n9999999999,0,-9999999999,0\n")
        result = self.compare(messages, snapshots)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("rows=6 processed=5 skipped=1 rejected=0 unsupported=0", result.stdout)
        self.assertIn("snapshot_rows=5 depth=1 exact_rows=5", result.stdout)
        self.assertIn("exact_levels=6 missing_prices=0 below_quantity=0 above_quantity=0",
                      result.stdout)

    def test_rank_and_same_price_volume_are_independent(self):
        messages = "1,1,1,8,100,1\n2,1,2,12,110,-1\n"
        snapshots = ("110,10,101,1,120,1,100,8\n"
                     "110,10,100,10,120,1,90,10\n")
        result = self.compare(messages, snapshots)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("snapshot_rows=2 depth=2 exact_rows=0", result.stdout)
        self.assertIn("exact_levels=1 missing_prices=5 below_quantity=1 above_quantity=1 "
                      "rank_mismatches=6", result.stdout)

    def test_extra_depth_only_matters_inside_the_snapshot(self):
        messages = "1,1,1,8,100,1\n2,1,2,5,90,1\n3,1,3,4,80,1\n"
        snapshots = ("9999999999,0,-9999999999,0\n"
                     "9999999999,0,100,8\n9999999999,0,100,8\n")
        result = self.compare(messages, snapshots)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("snapshot_rows=3 depth=1 exact_rows=2", result.stdout)
        self.assertIn("unexpected_levels=1", result.stdout)

    def test_rejected_and_non_displayed_rows_keep_alignment(self):
        messages = ("1,1,1,8,100,1\n2,4,99,1,100,1\n3,1,1,5,100,1\n"
                    "4,5,0,10,100,1\n5,6,0,1,100,-1\n6,7,0,0,0,-1\n")
        result = self.compare(messages, "9999999999,0,100,8\n" * 6)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("rows=6 processed=1 skipped=2 rejected=2 unsupported=1", result.stdout)
        self.assertIn("snapshot_rows=6 depth=1 exact_rows=6", result.stdout)

    def test_rejects_bad_snapshot_files(self):
        row = "110,20,100,10"
        for bad in ["", row + ",", row + "x", "110,20,100", "110,0,100,10",
                    "110,20,100,0", "110,-1,100,10", "110,18446744073709551616,100,10",
                    row + ",110,4,99,3", row + ",120,4,101,3",
                    "9999999999,0,100,10,120,4,90,5", row + ",120,4,90,5"]:
            with self.subTest(bad=bad):
                result = self.compare("1,1,1,10,100,1\n2,1,2,20,110,-1\n", row + "\n" + bad)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("row 2", result.stderr)
        self.assertNotEqual(self.compare("1,1,1,10,100,1\n", row + "\n" + row).returncode, 0)
        self.assertNotEqual(self.compare("", "").returncode, 0)

    def test_no_synthetic_fallback(self):
        with tempfile.TemporaryDirectory() as directory:
            for args in [[], [str(Path(directory) / "missing.csv")], ["--grpc"]]:
                result = subprocess.run(
                    [engine, "--historical", *args], text=True, capture_output=True, timeout=5,
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn("synthetic", result.stderr)


if __name__ == "__main__":
    unittest.main()
