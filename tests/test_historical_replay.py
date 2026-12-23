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
