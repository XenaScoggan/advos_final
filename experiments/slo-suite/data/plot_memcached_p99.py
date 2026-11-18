"""Memcached p99 over time. One panel per workload, every scheduler on each panel."""

import re
from pathlib import Path

from data.results import SCHEDULERS, SIDELOADS, color, graphs_dir, load_runs, order

# memtier --realtime-latencies, one completed second. Latency is in milliseconds.
_INST = re.compile(
    r"\[RUN #\d+\s+[\d.]+%\s+(\d+)s\] latency \[inst\s*\] n=\S+"
    r"\s+p50\s+[\d.]+\*?"
    r"\s+p95\s+[\d.]+\*?"
    r"\s+p99\s+([\d.]+)\*?"
)
def _p99(path):
    """Seconds and p99 in microseconds. The worst sample wins a shared second."""
    best = {}
    for line in Path(path).read_text(errors="replace").splitlines():
        match = _INST.search(line)
        if match is None:
            continue
        second = int(match.group(1))
        p99 = float(match.group(2)) * 1000
        best[second] = max(best.get(second, p99), p99)
    if not best:
        return [], []
    seconds = sorted(best)
    return seconds, [best[second] for second in seconds]


def plot(results):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.lines import Line2D

    results = Path(results)
    runs = load_runs(results)
    schedulers = order((run["sched"] for run in runs), SCHEDULERS)
    sideloads = order((run["sideload"] for run in runs), SIDELOADS)
    slo_values = sorted({run["slo_us"] for run in runs if run["slo_us"] is not None})
    by_load = {}
    for run in runs:
        by_load.setdefault(run["sideload"], []).append(run)

    columns = min(3, len(sideloads)) or 1
    rows = (len(sideloads) + columns - 1) // columns
    figure, axes = plt.subplots(
        rows,
        columns,
        figsize=(4.4 * columns, 4.6 * rows),
        sharex=True,
        sharey=True,
        squeeze=False,
    )
    flat = axes.ravel()
    for axis, name in zip(flat, sideloads):
        for run in by_load.get(name, []):
            seconds, p99 = _p99(run["dir"] / "memtier.txt")
            if not seconds:
                continue
            index = schedulers.index(run["sched"])
            axis.plot(
                seconds,
                p99,
                color=color(run["sched"], index),
                linewidth=1.4,
            )
        for slo in slo_values:
            axis.axhline(slo, color="red", linewidth=1.2, zorder=0)
        axis.set_title(name)
        axis.set_xlabel("time (s)")
        axis.grid(True, alpha=0.3)
    for axis in flat[len(sideloads) :]:
        axis.set_visible(False)
    for row in axes:
        row[0].set_ylabel("p99 latency (µs)")
    handles = [
        Line2D([0], [0], color=color(sched, index), linewidth=2, label=sched)
        for index, sched in enumerate(schedulers)
    ]
    if slo_values:
        handles.append(
            Line2D(
                [0],
                [0],
                color="red",
                linewidth=1.2,
                label="SLO " + ", ".join(f"{slo:g}" for slo in slo_values) + " µs",
            )
        )
    figure.suptitle("Memcached p99")
    figure.legend(
        handles=handles,
        loc="center left",
        bbox_to_anchor=(1.0, 0.5),
        frameon=False,
    )
    figure.tight_layout()
    dest = graphs_dir(results) / "memcached-p99.png"
    figure.savefig(dest, bbox_inches="tight")
    plt.close(figure)
    return dest
