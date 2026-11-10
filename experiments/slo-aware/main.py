#!/usr/bin/env python3

import argparse
import signal
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from config.config import load
from runner.experiment import Experiment

HERE = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description="SLO-aware memcached experiment")
    parser.add_argument("cores", type=int)
    parser.add_argument("sched")
    parser.add_argument("--config", type=Path, default=HERE / "config" / "default.yaml")
    args = parser.parse_args()

    experiment = Experiment(args.cores, args.sched, load(args.config))

    def _stop(signum, _frame):
        raise SystemExit(128 + signum)

    signal.signal(signal.SIGTERM, _stop)
    signal.signal(signal.SIGINT, _stop)
    try:
        experiment.run()
    finally:
        experiment.cleanup()


if __name__ == "__main__":
    main()
