#!/usr/bin/env python3
"""Plot memtier's per-second p50, p95, and p99 latency against the SLO."""

import re
import sys
from pathlib import Path

# memtier --realtime-latencies, one completed second ("inst"), latencies in ms.
# Example: [RUN #1   3%   0s] latency [inst    ] n=59945    p50  0.311   p95  0.400   p99  0.551 ms
_INST = re.compile(
    r"\[RUN #\d+\s+[\d.]+%\s+(\d+)s\] latency \[inst\s*\] n=\S+"
    r"\s+p50\s+([\d.]+)\*?"
    r"\s+p95\s+([\d.]+)\*?"
    r"\s+p99\s+([\d.]+)\*?"
)


def parse_latency(path):
    """Return seconds and p50/p95/p99 in microseconds from a memtier log."""
    # Concurrent memtiers share a second. Keep the worst sample from that second.
    best = {}
    for line in Path(path).read_text(errors="replace").splitlines():
        match = _INST.search(line)
        if match is None:
            continue
        second = int(match.group(1))
        sample = {
            name: float(match.group(group)) * 1000
            for name, group in (("p50", 2), ("p95", 3), ("p99", 4))
        }
        slot = best.setdefault(second, sample)
        for name, value in sample.items():
            slot[name] = max(slot[name], value)
    if not best:
        raise SystemExit(
            f"no per-second p50/p95/p99 in {path}; "
            "memtier needs --realtime-latencies and --print-percentiles=50,95,99"
        )
    seconds = sorted(best)
    series = {name: [best[second][name] for second in seconds] for name in ("p50", "p95", "p99")}
    return seconds, series


def plot(path, dest, slo_us, label):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    seconds, series = parse_latency(path)
    figure, axis = plt.subplots(figsize=(10, 5))
    for name in ("p50", "p95", "p99"):
        axis.plot(seconds, series[name], label=name)
    axis.axhline(slo_us, color="red", linewidth=1.5, label=f"SLO {slo_us} µs")
    axis.set_title(f"Memcached request latencies - {label}")
    axis.set_xlabel("time (s)")
    axis.set_ylabel("latency (µs)")
    axis.legend(loc="upper right")
    axis.grid(True, alpha=0.3)
    figure.tight_layout()
    figure.savefig(dest)
    plt.close(figure)


def main():
    if len(sys.argv) not in (4, 5):
        raise SystemExit(f"usage: {sys.argv[0]} memtier.txt memcached-latency.png slo-us [label]")
    label = sys.argv[4] if len(sys.argv) == 5 else ""
    plot(Path(sys.argv[1]), Path(sys.argv[2]), float(sys.argv[3]), label)


if __name__ == "__main__":
    main()
