#!/usr/bin/env python3
"""Plot perf stat counters for memcached and the sideload (gapbs or stress-ng) on one chart."""

import re
import sys
from pathlib import Path

# One grouped bar per line in the perf stat summary. task-clock is milliseconds.
FIELDS = (
    ("task-clock", "task-clock (ms)"),
    ("context-switches", "context-switches"),
    ("cpu-migrations", "cpu-migrations"),
    ("page-faults", "page-faults"),
    ("cycles", "cycles"),
    ("instructions", "instructions"),
    ("cache-references", "cache-references"),
    ("cache-misses", "cache-misses"),
    ("l2_cache_accesses_from_dc_misses", "L2 accesses from L1 miss"),
    ("l2_cache_misses_from_dc_misses", "L2 misses"),
)


def parse_perf_stat(path):
    """Return counter values and the elapsed seconds from a perf stat file."""
    text = Path(path).read_text()
    counters = {}
    for line in text.splitlines():
        match = re.match(
            r"\s*([\d,\.]+)\s+(?:msec\s+)?([A-Za-z][A-Za-z0-9_:-]*)",
            line,
        )
        if match is None:
            continue
        counters[match.group(2)] = float(match.group(1).replace(",", ""))
    elapsed = re.search(r"([\d.]+) seconds time elapsed", text)
    if "task-clock" not in counters:
        raise SystemExit(f"no perf stat counters in {path}")
    return counters, float(elapsed.group(1)) if elapsed else None


def plot(series, dest, label=""):
    """series is (name, path) pairs, drawn as adjacent bars on a log scale."""
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    parsed = []
    for name, path in series:
        # One perf run that could not attach must not cost the other plots of the run.
        try:
            parsed.append((name, *parse_perf_stat(path)))
        except (OSError, SystemExit) as error:
            print(f"⚠️  perf counters for {name} left out of {Path(dest).name}: {error}")
    if not parsed:
        print(f"⚠️  no perf counters to plot, {Path(dest).name} not written")
        return
    fields = [
        (field, title)
        for field, title in FIELDS
        if any(field in counters for _name, counters, _elapsed in parsed)
    ]
    figure, axis = plt.subplots(figsize=(12, 5))
    count = len(parsed)
    width = 0.8 / count
    positions = list(range(len(fields)))
    for index, (name, counters, _elapsed) in enumerate(parsed):
        offset = (index - (count - 1) / 2) * width
        values = [counters.get(field, 0) for field, _title in fields]
        axis.bar(
            [position + offset for position in positions],
            [value if value > 0 else float("nan") for value in values],
            width,
            label=name,
        )
    axis.set_yscale("log")
    axis.set_xticks(
        positions, [title for _field, title in fields], rotation=20, ha="right"
    )
    axis.set_title(f"Perf counters - {label}")
    axis.set_ylabel("count (log scale)")
    axis.legend(loc="upper right")
    axis.grid(True, axis="y", alpha=0.3)
    figure.tight_layout()
    figure.savefig(dest)
    plt.close(figure)


def main():
    if len(sys.argv) < 4:
        raise SystemExit(
            f"usage: {sys.argv[0]} perf-stat.png label perf-stat-memcached.txt "
            "[perf-stat-gapbs.txt ...]"
        )
    dest = Path(sys.argv[1])
    label = sys.argv[2]
    series = []
    for arg in sys.argv[3:]:
        path = Path(arg)
        name = path.stem.removeprefix("perf-stat-")
        series.append((name, path))
    plot(series, dest, label)


if __name__ == "__main__":
    main()
