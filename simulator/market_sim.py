
"""
market_sim.py — Stochastic Market Simulator

Generates synthetic but statistically realistic order flow using:
  1. GBM       — mid-price process
  2. Poisson   — order arrival times (non-homogeneous, U-shaped intraday)
  3. OU        — bid-ask spread process

Output: Lobster-format CSV that the C++ engine can consume directly
        i.e. same format as real NASDAQ data we used in M4

Usage:
    python3 market_sim.py                    # default 100K orders
    python3 market_sim.py --n 500000         # 500K orders
    python3 market_sim.py --out custom.csv   # custom output path
"""

import numpy as np
import matplotlib.pyplot as plt
import argparse
import os

# ── reproducibility ──────────────────────────────────────────
np.random.seed(42)

# ── market parameters ────────────────────────────────────────
S0       = 175.0        # initial stock price ($)
MU       = 0.0          # drift (zero for intraday simulation)
SIGMA    = 0.02         # volatility (2% daily, typical large-cap)
DT       = 1.0 / 23400  # time step in seconds

# Ornstein-Uhlenbeck spread parameters
SPREAD_MEAN  = 0.02     # mean spread ($0.02 = 2 cents, typical AAPL)
SPREAD_THETA = 2.0      # mean reversion speed (higher = faster revert)
SPREAD_SIGMA = 0.005    # spread volatility
SPREAD_MIN   = 0.01     # minimum spread (one tick = $0.01)

# Poisson arrival rate parameters
# U-shaped intraday: high at open, low midday, high at close
LAMBDA_BASE  = 50.0     # base orders per second at midday
LAMBDA_OPEN  = 200.0     # peak rate at open/close
MARKET_OPEN  = 34200    # 9:30am in seconds since midnight
MARKET_CLOSE = 57600    # 4:00pm in seconds since midnight

# price fixed-point multiplier — matches Lobster format
# $175.23 → 1752300 (multiply by 10000)
PRICE_SCALE  = 10000


def lambda_t(t: float) -> float:
    """
    U-shaped intraday intensity.
    Two Gaussian bumps — one at open, one at close.
    Wide enough to cover ~1 hour on each side.
    """
    # normalize t to [0, 1] over trading day
    total = MARKET_CLOSE - MARKET_OPEN
    u = (t - MARKET_OPEN) / total   # 0 = open, 1 = close

    # Gaussians centered at u=0.05 (open) and u=0.95 (close)
    # std=0.15 gives ~1 hour width on each side
    bump_open  = np.exp(-0.5 * ((u - 0.05) / 0.15) ** 2)
    bump_close = np.exp(-0.5 * ((u - 0.95) / 0.15) ** 2)

    rate = LAMBDA_BASE + (LAMBDA_OPEN - LAMBDA_BASE) * (
        bump_open + bump_close
    )
    return max(rate, LAMBDA_BASE)



def simulate_gbm(n_steps: int) -> np.ndarray:
    """
    Geometric Brownian Motion — mid-price path.

    Discrete Euler-Maruyama:
        S(t+dt) = S(t) * exp((μ - σ²/2)*dt + σ*√dt*Z)
    where Z ~ N(0,1)

    Returns array of prices, length n_steps+1
    """
    prices    = np.zeros(n_steps + 1)
    prices[0] = S0

    # σ scaled to per-second: σ_daily / √(steps_per_day)
    sigma_dt = SIGMA / np.sqrt(n_steps)
    drift_dt = (MU - 0.5 * SIGMA**2) / n_steps

    # standard normal shocks
    Z = np.random.standard_normal(n_steps)

    for i in range(n_steps):
        prices[i+1] = prices[i] * np.exp(
            drift_dt + sigma_dt * Z[i]
        )

    return prices


def simulate_ou_spread(n_steps: int) -> np.ndarray:
    """
    Ornstein-Uhlenbeck process — bid-ask spread.

    Discrete OU:
        X(t+dt) = X(t) + θ*(μ - X(t))*dt + σ*√dt*Z
    where Z ~ N(0,1)

    Mean-reverts to SPREAD_MEAN.
    Clamped to SPREAD_MIN (can't have negative spread).

    Returns array of spreads, length n_steps+1
    """
    spreads    = np.zeros(n_steps + 1)
    spreads[0] = SPREAD_MEAN

    # scale noise to per-second
    sigma_dt = SPREAD_SIGMA / np.sqrt(n_steps)

    Z = np.random.standard_normal(n_steps)

    for i in range(n_steps):
        spreads[i+1] = spreads[i] + \
            SPREAD_THETA * (SPREAD_MEAN - spreads[i]) / n_steps + \
            sigma_dt * Z[i]
        spreads[i+1] = max(spreads[i+1], SPREAD_MIN)

    return spreads


def simulate_arrivals(n_target: int) -> np.ndarray:
    """
    Generate exactly n_target arrival times spread across
    the trading day with U-shaped intensity.

    Approach: divide day into 5-min buckets,
    assign orders to buckets proportional to lambda_t,
    then uniformly distribute within each bucket.
    """
    total     = MARKET_CLOSE - MARKET_OPEN   # 23400 seconds
    n_buckets = 78                            # 78 × 5min = 6.5hr day

    bucket_size = total / n_buckets

    # compute lambda at center of each bucket
    bucket_centers = [
        MARKET_OPEN + (i + 0.5) * bucket_size
        for i in range(n_buckets)
    ]
    rates = np.array([lambda_t(t) for t in bucket_centers])

    # normalize rates to sum to n_target
    weights = rates / rates.sum()
    counts  = np.random.multinomial(n_target, weights)

    # for each bucket, sample 'count' uniform times
    times = []
    for i, count in enumerate(counts):
        if count == 0:
            continue
        bucket_start = MARKET_OPEN + i * bucket_size
        bucket_end   = bucket_start + bucket_size
        bucket_times = np.random.uniform(
            bucket_start, bucket_end, count)
        times.extend(bucket_times)

    times = np.sort(np.array(times))
    return times


def generate_orders(n_target: int, output_path: str):
    """
    Generate n_target synthetic orders and write to CSV.

    Output format matches Lobster exactly:
        Time, Type, OrderID, Size, Price, Direction
    """
    print(f"Generating {n_target:,} synthetic orders...")
    print(f"  S0={S0}, σ={SIGMA}, spread_mean={SPREAD_MEAN}")

    # simulate full trading day
    duration   = MARKET_CLOSE - MARKET_OPEN
    n_steps    = duration   # one step per second

    # simulate all three processes
    print("  Simulating GBM mid-price...")
    prices  = simulate_gbm(n_steps) 

    print("  Simulating OU spread...")
    spreads = simulate_ou_spread(n_steps)

    print("  Simulating Poisson arrivals...")
    arrival_times = simulate_arrivals(n_target)

    print(f"  Total arrivals generated: {len(arrival_times):,}")

    # if we got fewer than target, tile the day
    # while len(arrival_times) < n_target:
    #     extra = simulate_arrivals(duration)
    #     arrival_times = np.concatenate([arrival_times, extra])

    # trim to target
    # arrival_times = arrival_times[:n_target]
    arrival_times = np.sort(arrival_times)

    # ── generate order rows ──────────────────────────────────
    rows = []

    # track active order IDs for cancellations
    active_order_ids = []
    next_order_id    = 1

    # cancel probability — ~30% of orders are cancels
    # realistic: HFT firms cancel 90%+ but for our sim 30% is good
    CANCEL_PROB = 0.30

    for i, t in enumerate(arrival_times):
        # which second are we in?
        sec_idx = min(int(t - MARKET_OPEN), n_steps - 1)

        mid   = prices[sec_idx]
        sprd  = spreads[sec_idx]

        # decide: new order or cancel?
        is_cancel = (
            len(active_order_ids) > 10 and
            np.random.random() < CANCEL_PROB
        )

        if is_cancel:
            # cancel a random existing order
            cancel_idx = np.random.randint(len(active_order_ids))
            cancel_id  = active_order_ids.pop(cancel_idx)

            # Removing the entire ID is a LOBSTER deletion.
            event_type = 3
            # direction doesn't matter for cancel but must be valid
            direction  = 1
            price_fp   = int(mid * PRICE_SCALE)
            size       = 100

            rows.append(
                f"{t:.9f},{event_type},{cancel_id},"
                f"{size},{price_fp},{direction}"
            )

        else:
            # new limit order — type 1
            event_type = 1
            order_id   = next_order_id
            next_order_id += 1
            active_order_ids.append(order_id)

            # direction: BUY or SELL with slight imbalance
            # slightly more buys during uptrend — realistic
            buy_prob  = 0.5 + 0.1 * np.sign(MU)
            direction = 1 if np.random.random() < buy_prob else -1

            # price: mid ± half spread, with noise
            half_spread = sprd / 2.0
            if direction == 1:
                # buyer: bid below mid
                price = mid - half_spread + \
                        np.random.uniform(0, half_spread * 0.5)
            else:
                # seller: ask above mid
                price = mid + half_spread - \
                        np.random.uniform(0, half_spread * 0.5)

            # convert to fixed-point integer
            price_fp = int(price * PRICE_SCALE)

            # size: log-normal — most orders small, few large
            size = max(1, int(np.random.lognormal(
                mean=4.5, sigma=1.0)))
            size = min(size, 10000)   # cap at 10K shares

            rows.append(
                f"{t:.9f},{event_type},{order_id},"
                f"{size},{price_fp},{direction}"
            )

    # ── write CSV ────────────────────────────────────────────
    os.makedirs(os.path.dirname(output_path)
                if os.path.dirname(output_path) else '.', exist_ok=True)

    with open(output_path, 'w') as f:
        f.write("Time,Type,OrderID,Size,Price,Direction\n")
        for row in rows:
            f.write(row + "\n")

    print(f"\nWrote {len(rows):,} orders to {output_path}")
    return rows, prices, spreads, arrival_times


def plot_simulation(prices, spreads, arrival_times, output_dir):
    """
    Generate 3 plots showing what we simulated.
    Saved as PNG — put in README.
    """
    fig, axes = plt.subplots(3, 1, figsize=(12, 10))
    fig.suptitle('Stochastic Market Simulation', fontsize=14)

    # time axis in hours
    duration = MARKET_CLOSE - MARKET_OPEN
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
        'Order Arrivals (Non-homogeneous Poisson — U-shaped)')
    axes[2].set_ylabel('Orders per 5 min')
    axes[2].set_xlabel('Time (hours)')
    axes[2].grid(True, alpha=0.3)

    plt.tight_layout()
    plot_path = os.path.join(output_dir, 'simulation_plots.png')
    plt.savefig(plot_path, dpi=150, bbox_inches='tight')
    print(f"Plots saved to {plot_path}")
    plt.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(
        description='Stochastic market order simulator')
    parser.add_argument('--n',   type=int,
                        default=100_000,
                        help='number of orders to generate')
    parser.add_argument('--out', type=str,
                        default='../data/synthetic_orders.csv',
                        help='output CSV path')
    parser.add_argument('--plot', action='store_true',
                        help='generate plots')
    parser.add_argument('--plot-dir', type=str,
                        default='../data',
                        help='directory to save plots')
    args = parser.parse_args()

    rows, prices, spreads, arrivals = generate_orders(
        args.n, args.out)

    if args.plot:
        plot_simulation(prices, spreads, arrivals, args.plot_dir)

    print("\nDone. Feed to engine with:")
    print(f"  ./engine {args.out}")