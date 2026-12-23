import os
from pathlib import Path
import subprocess
import sys
import unittest


engine = Path(__file__).resolve().parents[1] / "build-debug" / "engine"
allowed = sorted(os.sched_getaffinity(0))


class WorkerAffinity(unittest.TestCase):
    def check_placement(self, mask, producer, consumer):
        os.sched_setaffinity(0, mask)
        try:
            result = subprocess.run(
                [engine, "/dev/stdin"], text=True, capture_output=True, check=True,
                input="1,1,1,10,500,1\n2,1,2,10,500,-1\n", timeout=10,
            )
        finally:
            os.sched_setaffinity(0, allowed)

        self.assertIn(f"[producer] verified CPU {producer}\n", result.stderr)
        self.assertIn(f"[engine] verified CPU {consumer}\n", result.stderr)
        self.assertIn("Total trades:  1\n", result.stdout)

    def test_single_cpu(self):
        cpu = allowed[-1]
        self.check_placement({cpu}, cpu, cpu)

    @unittest.skipUnless(len(allowed) >= 2, "requires two allowed CPUs")
    def test_restricted_mask(self):
        first, last = allowed[0], allowed[-1]
        self.check_placement({first, last}, first, last)

    def test_prefer_separate_cores(self):
        root = Path("/sys/devices/system/cpu")
        first = allowed[0]
        sibling = None
        try:
            group = (root / f"cpu{first}/topology/thread_siblings_list").read_text()
            for cpu in allowed[1:]:
                current = (root / f"cpu{cpu}/topology/thread_siblings_list").read_text()
                if current == group:
                    sibling = cpu
                elif sibling is not None:
                    break
            else:
                self.skipTest("requires an allowed sibling pair followed by another core")
        except OSError:
            self.skipTest("CPU topology unavailable")

        self.check_placement({first, sibling}, first, sibling)
        self.check_placement({first, sibling, cpu}, first, cpu)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        engine = sys.argv.pop(1)
    unittest.main()
