
"""
feed_engine.py — runs simulator then feeds output to engine binary

Usage:
    python3 feed_engine.py --n 100000 --engine ../build/engine
"""

import subprocess
import argparse
import os
import time

def run(args):
    out_csv = '../data/synthetic_orders.csv'

    # step 1: generate synthetic data
    print("=== Step 1: Generating synthetic market data ===")
    t0 = time.time()
    subprocess.run([
        'python3', 'market_sim.py',
        '--n',   str(args.n),
        '--out', out_csv,
        '--plot'
    ], check=True)
    print(f"Generation time: {time.time()-t0:.1f}s\n")

    # step 2: feed to C++ engine
    print("=== Step 2: Running C++ matching engine ===")
    t1 = time.time()
    result = subprocess.run([
        args.engine, out_csv
    ], capture_output=True, text=True)

    print(result.stdout)
    if result.stderr:
        print("STDERR:", result.stderr)
    print(f"Engine time: {time.time()-t1:.1f}s")

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--n',      type=int,   default=100_000)
    parser.add_argument('--engine', type=str,
                        default='../build/engine')
    args = parser.parse_args()
    run(args)