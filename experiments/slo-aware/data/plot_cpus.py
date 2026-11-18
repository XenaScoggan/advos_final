#!/usr/bin/env python3
"""Plot how many CPUs dyn-1 has given to memcached, one point per scheduler report."""

import re
import sys
from pathlib import Path

_CPUS = re.compile(r"slo_cpus=(\S+)")
_DT = re.compile(r"dt_ms=(\d+)")


def parse_cpus(path):
    """Return seconds and the memcached CPU count.

    A line with dt_ms is that many milliseconds after the previous report.
    Older logs have no dt_ms and are one second apart.
    """
    counts = []
    step = 1.0
    for line in Path(path).read_text(errors="replace").splitlines():
        match = _CPUS.search(line)
        if match is None:
            continue
        dt = _DT.search(line)
        if dt is not None:
            step = int(dt.group(1)) / 1000
        cpus = match.group(1)
        counts.append(0 if cpus == "-" else len(cpus.split(",")))
    if not counts:
        raise SystemExit(f"no slo_cpus lines in {path}")
    return [index * step for index in range(len(counts))], counts


def constant_series(count, end):
    """A linux-static run keeps the same memcached CPUs for the whole test."""
    return [0, end], [count, count]


def align_to_end(seconds, counts, end):
    """Move dyn-1's reports so the last one sits on memtier's last second."""
    shift = end - seconds[-1]
    shifted = [second + shift for second in seconds]
    kept_seconds = []
    kept_counts = []
    previous = counts[0]
    for second, count in zip(shifted, counts):
        if second < 0:
            previous = count
            continue
        if not kept_seconds and second > 0:
            kept_seconds.append(0)
            kept_counts.append(previous)
        kept_seconds.append(second)
        kept_counts.append(count)
    return kept_seconds, kept_counts


def plot(path, dest, label="", count=None, until=None):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    if count is not None:
        seconds, counts = constant_series(count, 0 if until is None else until)
    else:
        seconds, counts = parse_cpus(path)
    figure, axis = plt.subplots(figsize=(10, 5))
    axis.step(seconds, counts, where="post")
    axis.set_title(f"Memcached CPUs - {label}")
    axis.set_xlabel("time (s)")
    axis.set_ylabel("CPUs")
    axis.set_ylim(0, max(counts) + 1)
    axis.grid(True, alpha=0.3)
    figure.tight_layout()
    figure.savefig(dest)
    plt.close(figure)


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit(f"usage: {sys.argv[0]} scx_dyn-1.txt memcached-cpus.png [label]")
    label = sys.argv[3] if len(sys.argv) == 4 else ""
    plot(Path(sys.argv[1]), Path(sys.argv[2]), label)


if __name__ == "__main__":
    main()
