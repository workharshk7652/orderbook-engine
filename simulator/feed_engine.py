"""Generate a synthetic workload and replay it through the matching engine."""

import argparse
from pathlib import Path
import subprocess
import time

import market_sim


def run(args):
    start = time.perf_counter()
    market_sim.run(args)
    print(f"Generation time: {time.perf_counter() - start:.1f}s", flush=True)
    start = time.perf_counter()
    subprocess.run([args.engine, args.out], check=True)
    print(f"Engine time: {time.perf_counter() - start:.1f}s")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    market_sim.workload_arguments(parser)
    parser.set_defaults(plot=True)
    parser.add_argument("--engine", default=Path(__file__).resolve().parents[1] / "build" / "engine")
    try:
        run(parser.parse_args())
    except ValueError as error:
        parser.error(str(error))
