#!/usr/bin/env python3
"""Plot memtier's per-second request rate. Concurrent processes are summed."""

import re
import sys
from pathlib import Path

# Example: [RUN #1   3%   1s] throughput 11,796 (avg: 6,911) ops/sec ...
_THROUGHPUT = re.compile(
    r"\[RUN #\d+\s+[\d.]+%\s+(\d+)s\] throughput\s+([\d,]+)"
)
_PROCESS = re.compile(r"^# process (\d+)\s*$")


def parse_throughput(path):
    """Return seconds and aggregate requests/s. A repeated second keeps the last sample."""
    per_process = {}
    process = 0
    for line in Path(path).read_text(errors="replace").splitlines():
        header = _PROCESS.match(line)
        if header:
            process = int(header.group(1))
            continue
        match = _THROUGHPUT.search(line)
        if match is None:
            continue
        second = int(match.group(1))
        rate = float(match.group(2).replace(",", ""))
        per_process.setdefault(process, {})[second] = rate
    totals = {}
    for rates in per_process.values():
        for second, rate in rates.items():
            totals[second] = totals.get(second, 0.0) + rate
    if not totals:
        raise SystemExit(f"no per-second throughput in {path}")
    seconds = sorted(totals)
    return seconds, [totals[second] for second in seconds]


def plot(path, dest, label=""):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    seconds, rates = parse_throughput(path)
    figure, axis = plt.subplots(figsize=(10, 5))
    axis.plot(seconds, rates)
    axis.set_title(f"Memtier requests/s - {label}")
    axis.set_xlabel("time (s)")
    axis.set_ylabel("requests/s")
    axis.grid(True, alpha=0.3)
    figure.tight_layout()
    figure.savefig(dest)
    plt.close(figure)


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit(f"usage: {sys.argv[0]} memtier.txt memtier-throughput.png [label]")
    label = sys.argv[3] if len(sys.argv) == 4 else ""
    plot(Path(sys.argv[1]), Path(sys.argv[2]), label)


if __name__ == "__main__":
    main()
