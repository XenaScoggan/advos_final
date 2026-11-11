import argparse
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from data.plot_memcached_p99 import plot as plot_memcached_p99
from data.plot_sideloads import plot as plot_sideloads


def main():
    parser = argparse.ArgumentParser(description="Plot one slo-suite results folder")
    parser.add_argument("folder", help="results folder name, e.g. 2026-11-11-16h17m23")
    args = parser.parse_args()
    results = HERE / "results" / args.folder
    if not results.is_dir():
        raise SystemExit(f"no such results folder {results}")
    print(plot_memcached_p99(results))
    print(plot_sideloads(results))


if __name__ == "__main__":
    main()
