"""Generate LOBSTER-format limit orders and deletions for simulated matching."""

import argparse
from dataclasses import dataclass
import heapq
import os
from pathlib import Path

import numpy as np

S0       = 175.0        # initial stock price ($)
MU       = 0.0          # drift (zero for intraday simulation)
SIGMA    = 0.02         # volatility (2% daily, typical large-cap)

# Ornstein-Uhlenbeck spread parameters
SPREAD_MEAN  = 0.02     # mean spread ($0.02 = 2 cents, typical AAPL)
SPREAD_THETA = 2.0      # mean reversion speed (higher = faster revert)
SPREAD_SIGMA = 0.005    # spread volatility
SPREAD_MIN   = 0.01     # minimum spread (one tick = $0.01)

# Relative weights normalized to the requested daily count.
LAMBDA_BASE  = 50.0
LAMBDA_OPEN  = 200.0
MARKET_OPEN  = 34200    # 9:30am in seconds since midnight
MARKET_CLOSE = 57600    # 4:00pm in seconds since midnight

# price fixed-point multiplier — matches Lobster format
# $175.23 → 1752300 (multiply by 10000)
PRICE_SCALE  = 10000


def lambda_t(t):
    """Relative intraday intensity with peaks near the open and close."""
    u = (t - MARKET_OPEN) / (MARKET_CLOSE - MARKET_OPEN)
    opening = np.exp(-0.5 * ((u - 0.05) / 0.15) ** 2)
    closing = np.exp(-0.5 * ((u - 0.95) / 0.15) ** 2)
    return LAMBDA_BASE + (LAMBDA_OPEN - LAMBDA_BASE) * (opening + closing)


def simulate_gbm(n_steps, rng=None):
    """Exact log returns over one trading day split into equal steps."""
    if n_steps <= 0:
        raise ValueError("steps must be positive")
    rng = np.random.default_rng(rng)
    dt = 1.0 / n_steps
    returns = rng.normal((MU - 0.5 * SIGMA**2) * dt, SIGMA * np.sqrt(dt), n_steps)
    return S0 * np.exp(np.r_[0.0, np.cumsum(returns)])


def simulate_ou_spread(n_steps, rng=None):
    """Use the exact OU transition before applying the minimum spread."""
    if n_steps <= 0:
        raise ValueError("steps must be positive")
    rng = np.random.default_rng(rng)
    decay = np.exp(-SPREAD_THETA / n_steps)
    scale = SPREAD_SIGMA * np.sqrt(-np.expm1(-2 * SPREAD_THETA / n_steps) / (2 * SPREAD_THETA))
    spreads = np.empty(n_steps + 1)
    spreads[0] = SPREAD_MEAN
    for i, shock in enumerate(rng.normal(0, scale, n_steps)):
        value = SPREAD_MEAN + decay * (spreads[i] - SPREAD_MEAN) + shock
        spreads[i + 1] = max(SPREAD_MIN, value)
    return spreads


def simulate_arrivals(n_target, mode="fixed", rng=None):
    """Five-minute constant rates. n_target is the count or expected daily count."""
    if n_target < 0:
        raise ValueError("n must be nonnegative")
    rng = np.random.default_rng(rng)
    starts = np.arange(MARKET_OPEN, MARKET_CLOSE, 300)
    rates = lambda_t(starts + 150)
    weights = rates / rates.sum()
    if mode == "fixed":
        counts = rng.multinomial(n_target, weights)
    elif mode == "poisson":
        counts = rng.poisson(n_target * weights)
    else:
        raise ValueError("arrivals must be fixed or poisson")
    times = np.empty(counts.sum())
    offset = 0
    for start, count in zip(starts, counts):
        times[offset:offset + count] = np.sort(rng.uniform(start, start + 300, count))
        offset += count
    return times


@dataclass
class RestingOrder:
    id: int
    quantity: int
    price: int
    side: int
    index: int


class ActiveOrders:
    """Track remaining quantities so cancellation sampling follows simulated fills."""

    def __init__(self):
        self.active = []
        self.heaps = {1: [], -1: []}

    def _remove(self, order):
        last = self.active.pop()
        if order is not last:
            self.active[order.index] = last
            last.index = order.index
        order.quantity = 0
        # Bound lazy deletion storage even when fills drain the opposite side.
        for heap in self.heaps.values():
            if len(heap) > 2 * len(self.active) + 64:
                heap[:] = [entry for entry in heap if entry[2].quantity]
                heapq.heapify(heap)

    def cancel(self, index):
        order = self.active[index]
        fields = (order.id, order.quantity, order.price, order.side)
        self._remove(order)
        return fields

    def submit(self, order_id, quantity, price, side):
        opposite = self.heaps[-side]
        while opposite and quantity:
            resting = opposite[0][2]
            if not resting.quantity:
                heapq.heappop(opposite)
                continue
            if (price - resting.price) * side < 0:
                break
            filled = min(quantity, resting.quantity)
            quantity -= filled
            resting.quantity -= filled
            if not resting.quantity:
                heapq.heappop(opposite)
                self._remove(resting)

        if quantity:
            order = RestingOrder(order_id, quantity, price, side, len(self.active))
            self.active.append(order)
            # Monotonic submission IDs break price ties in FIFO order.
            heapq.heappush(self.heaps[side], (-side * price, order_id, order))


def generate_orders(n_target, output_path, *, seed=42, arrivals="fixed",
                    cancel_prob=0.30, buy_prob=0.50):
    if not (0 <= cancel_prob <= 1 and 0 <= buy_prob <= 1):
        raise ValueError("cancel and buy probabilities must be between 0 and 1")
    duration = MARKET_CLOSE - MARKET_OPEN
    rng = np.random.default_rng(seed)
    prices = simulate_gbm(duration, rng)
    spreads = simulate_ou_spread(duration, rng)
    times = simulate_arrivals(n_target, arrivals, rng)

    book = ActiveOrders()
    rows = []
    next_id = 1
    for t in times:
        if book.active and rng.random() < cancel_prob:
            order_id, size, price, side = book.cancel(rng.integers(len(book.active)))
            event_type = 3
        else:
            event_type = 1
            order_id = next_id
            next_id += 1
            step = int(t - MARKET_OPEN)
            side = 1 if rng.random() < buy_prob else -1
            offset = spreads[step] * rng.uniform(0.25, 0.5)
            price = round((prices[step] - side * offset) * PRICE_SCALE)
            size = min(10_000, max(1, int(rng.lognormal(mean=4.5, sigma=1.0))))
            book.submit(order_id, size, price, side)
        rows.append(f"{t:.9f},{event_type},{order_id},{size},{price},{side}")

    path = Path(output_path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w") as output:
        output.write("Time,Type,OrderID,Size,Price,Direction\n")
        for row in rows:
            output.write(row + "\n")
    return rows, prices, spreads, times


def plot_simulation(prices, spreads, arrival_times, output_dir):
    import matplotlib.pyplot as plt

    os.makedirs(output_dir, exist_ok=True)
    fig, axes = plt.subplots(3, 1, figsize=(12, 10))
    fig.suptitle('Stochastic Market Simulation', fontsize=14)

    # time axis in hours
    t_hours  = np.linspace(9.5, 16.0, len(prices))

    # ── plot 1: GBM mid-price ────────────────────────────────
    axes[0].plot(t_hours, prices, color='#2a6dd9', linewidth=0.8)
    axes[0].set_title('Mid-price (GBM)')
    axes[0].set_ylabel('Price ($)')
    axes[0].set_xlabel('Time (hours)')
    axes[0].grid(True, alpha=0.3)

    # ── plot 2: OU spread ────────────────────────────────────
    t_spread = np.linspace(9.5, 16.0, len(spreads))
    axes[1].plot(t_spread, spreads * 100,
                 color='#b8760a', linewidth=0.8)
    axes[1].axhline(y=SPREAD_MEAN * 100,
                    color='red', linestyle='--',
                    alpha=0.5, label=f'mean={SPREAD_MEAN*100:.1f}¢')
    axes[1].set_title('Bid-Ask Spread (Ornstein-Uhlenbeck)')
    axes[1].set_ylabel('Spread (cents)')
    axes[1].set_xlabel('Time (hours)')
    axes[1].legend()
    axes[1].grid(True, alpha=0.3)

    # ── plot 3: order arrival rate ───────────────────────────
    # bin arrivals into 5-minute buckets
    bins     = np.linspace(MARKET_OPEN, MARKET_CLOSE, 79)
    counts,_ = np.histogram(arrival_times, bins=bins)
    bin_hours= (bins[:-1] - MARKET_OPEN) / 3600 + 9.5

    axes[2].bar(bin_hours, counts,
                width=0.08, color='#2a7a3e', alpha=0.7)
    axes[2].set_title(
        'Order arrivals by time of day')
    axes[2].set_ylabel('Orders per 5 min')
    axes[2].set_xlabel('Time (hours)')
    axes[2].grid(True, alpha=0.3)

    plt.tight_layout()
    plot_path = os.path.join(output_dir, 'simulation_plots.png')
    plt.savefig(plot_path, dpi=150, bbox_inches='tight')
    print(f"Plots saved to {plot_path}")
    plt.close()


def workload_arguments(parser):
    parser.add_argument("--n", type=int, default=100_000,
                        help="daily event count (expected count for poisson)")
    parser.add_argument("--arrivals", choices=["fixed", "poisson"], default="fixed")
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--cancel-prob", type=float, default=0.30,
                        help="deletion probability when orders are resting")
    parser.add_argument("--buy-prob", type=float, default=0.50,
                        help="buy probability for new orders")
    data = Path(__file__).resolve().parents[1] / "data"
    parser.add_argument("--out", type=Path, default=data / "synthetic_orders.csv")
    parser.add_argument("--plot", action=argparse.BooleanOptionalAction, default=False)
    parser.add_argument("--plot-dir", type=Path, default=data)


def run(args):
    rows, prices, spreads, times = generate_orders(
        args.n, args.out, seed=args.seed, arrivals=args.arrivals,
        cancel_prob=args.cancel_prob, buy_prob=args.buy_prob)
    print(f"Wrote {len(rows):,} events to {args.out} ({args.arrivals}, seed={args.seed})")
    if args.plot:
        plot_simulation(prices, spreads, times, args.plot_dir)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    workload_arguments(parser)
    try:
        run(parser.parse_args())
    except ValueError as error:
        parser.error(str(error))
