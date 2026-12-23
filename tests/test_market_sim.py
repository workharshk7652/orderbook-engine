import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import numpy as np

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "simulator"))
import market_sim as sim


class MarketModels(unittest.TestCase):
    def test_gbm_log_returns(self):
        steps = 23_400
        prices = sim.simulate_gbm(steps, 44)
        self.assertEqual(prices[0], sim.S0)
        self.assertTrue(np.all(prices > 0))
        returns = np.diff(np.log(prices))
        self.assertAlmostEqual(returns.std() * np.sqrt(steps), sim.SIGMA, delta=0.0005)
        with patch.object(sim, "SIGMA", 0), patch.object(sim, "MU", 0.15):
            self.assertAlmostEqual(sim.simulate_gbm(10, 44)[-1], sim.S0 * np.exp(0.15))

    def test_ou_reversion_noise_and_floor(self):
        steps = 23_400
        spreads = sim.simulate_ou_spread(steps, 44)
        self.assertEqual(spreads[0], sim.SPREAD_MEAN)
        deviations = spreads - sim.SPREAD_MEAN
        decay = np.exp(-sim.SPREAD_THETA / steps)
        shocks = deviations[1:] - decay * deviations[:-1]
        scale = sim.SPREAD_SIGMA * np.sqrt((1 - decay**2) / (2 * sim.SPREAD_THETA))
        expected = np.random.default_rng(44).normal(0, scale, steps)
        np.testing.assert_allclose(shocks, expected, atol=1e-14)
        with patch.object(sim, "SPREAD_SIGMA", 1):
            self.assertEqual(sim.simulate_ou_spread(100, 1).min(), sim.SPREAD_MIN)

    def test_intraday_profile_and_fixed_count(self):
        times = sim.simulate_arrivals(100_000, "fixed", 44)
        self.assertEqual(len(times), 100_000)
        self.assertTrue(np.all(np.diff(times) >= 0))
        self.assertGreaterEqual(times[0], sim.MARKET_OPEN)
        self.assertLess(times[-1], sim.MARKET_CLOSE)
        edges = np.arange(sim.MARKET_OPEN, sim.MARKET_CLOSE + 1, 300)
        counts, _ = np.histogram(times, edges)
        rates = sim.lambda_t(edges[:-1] + 150)
        np.testing.assert_allclose(rates, rates[::-1])
        self.assertGreater(rates[0], 3 * rates[39])
        expected = len(times) * rates / rates.sum()
        self.assertTrue(np.all(abs(counts - expected) < 5 * np.sqrt(expected)))

    def test_poisson_count_mean_and_variance(self):
        rng = np.random.default_rng(44)
        counts = np.array([len(sim.simulate_arrivals(100, "poisson", rng))
                           for _ in range(1000)])
        self.assertAlmostEqual(counts.mean(), 100, delta=1.5)
        self.assertAlmostEqual(counts.var(), 100, delta=15)

    def test_boundaries_and_invalid_parameters(self):
        for mode in ("fixed", "poisson"):
            self.assertEqual(len(sim.simulate_arrivals(0, mode, 1)), 0)
        with self.assertRaises(ValueError):
            sim.simulate_arrivals(5, "invalid")
        with self.assertRaises(ValueError):
            sim.simulate_arrivals(-1)
        for kwargs in ({"buy_prob": -0.1}, {"cancel_prob": 1.01}, {"seed": -1}):
            with self.assertRaises(ValueError):
                sim.generate_orders(1, None, **kwargs)


class Workload(unittest.TestCase):
    def test_price_time_priority_and_partial_deletion(self):
        book = sim.ActiveOrders()
        book.submit(1, 5, 110, -1)
        book.submit(2, 7, 100, -1)
        book.submit(3, 8, 100, -1)
        book.submit(4, 11, 110, 1)
        self.assertEqual(len(book.active), 2)
        self.assertEqual(book.cancel(1), (3, 4, 100, -1))
        book.submit(5, 10, 110, 1)
        self.assertEqual(book.cancel(0), (5, 5, 110, 1))
        self.assertFalse(book.active)

    def test_cancelled_bids_are_never_filled(self):
        book = sim.ActiveOrders()
        book.submit(1, 5, 100, 1)
        book.submit(2, 3, 120, 1)
        book.submit(3, 7, 110, 1)
        self.assertEqual(book.cancel(1), (2, 3, 120, 1))
        book.submit(4, 8, 100, -1)
        self.assertEqual(book.cancel(0), (1, 4, 100, 1))
        self.assertFalse(book.active)

    def test_seed_reproduces_csv_and_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "orders.csv"
            for mode in ("fixed", "poisson"):
                first = sim.generate_orders(500, path, seed=44, arrivals=mode)
                original = path.read_bytes()
                other = sim.generate_orders(500, path, seed=45, arrivals=mode)
                second = sim.generate_orders(500, path, seed=44, arrivals=mode)
                self.assertNotEqual(first[0], other[0])
                self.assertEqual(original, path.read_bytes())
                for left, right in zip(first, second):
                    np.testing.assert_array_equal(left, right)

    def test_configurable_one_sided_mix(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "orders.csv"
            rows, *_ = sim.generate_orders(500, path, cancel_prob=1, buy_prob=0)
            for add, cancel in zip(rows[::2], rows[1::2]):
                self.assertEqual(add.split(",")[1], "1")
                self.assertEqual(cancel.split(",")[1], "3")
                self.assertEqual(add.split(",")[2:], cancel.split(",")[2:])
                self.assertTrue(add.endswith(",-1"))
            rows, *_ = sim.generate_orders(500, path, cancel_prob=0, buy_prob=1)
            self.assertTrue(all(r.split(",")[1] == "1" and r.endswith(",1") for r in rows))

    def test_feed_engine_forwards_options(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "orders.csv"
            run = subprocess.run(
                [sys.executable, "-B", root / "simulator/feed_engine.py", "--engine", engine,
                 "--out", path, "--n", "1000", "--seed", "44", "--arrivals", "poisson",
                 "--buy-prob", "1", "--cancel-prob", "0.7", "--no-plot"],
                cwd=directory, text=True, capture_output=True, check=True, timeout=15)
            rows = path.read_text().splitlines()[1:]
            expected, *_ = sim.generate_orders(1000, path, seed=44, arrivals="poisson",
                                               buy_prob=1, cancel_prob=0.7)
            self.assertEqual(rows, expected)
            self.assertIn(f"processed={len(rows)} ", run.stdout)
            self.assertIn("Total trades:  0", run.stdout)


if __name__ == "__main__":
    engine = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
