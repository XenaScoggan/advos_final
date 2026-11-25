#!/usr/bin/env python3
"""Plot how many CPUs a dynamic scheduler (dyn-1, dyn-2) has given to memcached, one point per report."""

import re
import sys
from pathlib import Path

_CPUS = re.compile(r"slo_cpus=(\S+)")
_DT = re.compile(r"dt_ms=(\d+)")
_P99 = re.compile(r"p99_us=(\d+)")


def parse_cpus(path):
    """Return seconds, memcached CPU count, and the p99 the scheduler had read.

    A line with dt_ms is that many milliseconds after the previous report.
    Older logs have no dt_ms and are one second apart. p99 is 0 when the line
    does not carry one.
    """
    seconds = []
    counts = []
    p99s = []
    elapsed = 0.0
    step = 1.0
    started = False
    for line in Path(path).read_text(errors="replace").splitlines():
        match = _CPUS.search(line)
        if match is None:
            continue
        dt = _DT.search(line)
        if dt is not None:
            step = int(dt.group(1)) / 1000
        if started:
            elapsed += step
        started = True
        p99 = _P99.search(line)
        cpus = match.group(1)
        seconds.append(elapsed)
        counts.append(0 if cpus == "-" else len(cpus.split(",")))
        p99s.append(int(p99.group(1)) if p99 else 0)
    if not counts:
        raise SystemExit(f"no slo_cpus lines in {path}")
    return seconds, counts, p99s


def has_cpu_reports(path):
    """True when `path` is a scheduler log with at least one slo_cpus= report line."""
    path = Path(path)
    if not path.is_file():
        return False
    with path.open(errors="replace") as log:
        return any(_CPUS.search(line) for line in log)


def constant_series(count, end):
    """A linux-static run keeps the same memcached CPUs for the whole test."""
    return [0, end], [count, count]


def _clip(seconds, counts, end):
    """Keep the reports that fall inside the memtier run."""
    kept_seconds = []
    kept_counts = []
    previous = counts[0]
    for second, count in zip(seconds, counts):
        if second < 0:
            previous = count
            continue
        if second > end:
            break
        if not kept_seconds and second > 0:
            kept_seconds.append(0)
            kept_counts.append(previous)
        kept_seconds.append(second)
        kept_counts.append(count)
    if not kept_seconds:
        raise SystemExit("scheduler CPU reports do not overlap the memtier run")
    return kept_seconds, kept_counts


def align_to_memtier(seconds, counts, p99s, memtier_seconds, memtier_p99, end):
    """Put scheduler reports on the memtier clock.

    The scheduler starts before memtier and keeps logging after it exits.
    Both clocks are wall time, and the first p99 memtier publishes is the
    first non-zero p99 in the scheduler log, so that pair is the anchor.
    """
    target = round(memtier_p99[0])
    anchor = next((index for index, p99 in enumerate(p99s) if p99 == target), None)
    if anchor is None:
        shift = end - seconds[-1]
    else:
        shift = memtier_seconds[0] - seconds[anchor]
    return _clip([second + shift for second in seconds], counts, end)


def align_to_end(seconds, counts, end):
    """Move the scheduler's reports so the last one sits on memtier's last second."""
    return _clip([second + (end - seconds[-1]) for second in seconds], counts, end)


def plot(path, dest, label="", count=None, until=None, seconds=None, counts=None):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    if seconds is None or counts is None:
        if count is not None:
            seconds, counts = constant_series(count, 0 if until is None else until)
        else:
            seconds, counts, _p99s = parse_cpus(path)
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
        raise SystemExit(
            f"usage: {sys.argv[0]} scx_<sched>.txt memcached-cpus.png [label]"
        )
    label = sys.argv[3] if len(sys.argv) == 4 else ""
    plot(Path(sys.argv[1]), Path(sys.argv[2]), label)


if __name__ == "__main__":
    main()
