"""Memcached p99 with requests/s on a second axis. One panel per workload."""

import re
from pathlib import Path

from data.plot_memcached_p99 import _p99
from data.results import SCHEDULERS, SIDELOADS, color, graphs_dir, load_runs, order

# Example: [RUN #1   3%   1s] throughput 11,796 (avg: 6,911) ops/sec ...
_THROUGHPUT = re.compile(
    r"\[RUN #\d+\s+[\d.]+%\s+(\d+)s\] throughput\s+([\d,]+)"
)
_PROCESS = re.compile(r"^# process (\d+)\s*$")


def _requests(path):
    """Seconds and requests/s. Concurrent memtier processes are summed."""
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
        return [], []
    seconds = sorted(totals)
    return seconds, [totals[second] for second in seconds]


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
    rate_axes = []
    peak = 0.0
    for axis, name in zip(flat, sideloads):
        rate_axis = axis.twinx()
        rate_axes.append(rate_axis)
        for run in by_load.get(name, []):
            index = schedulers.index(run["sched"])
            line_color = color(run["sched"], index)
            seconds, p99 = _p99(run["dir"] / "memtier.txt")
            if seconds:
                axis.plot(seconds, p99, color=line_color, linewidth=1.4)
            rate_seconds, rates = _requests(run["dir"] / "memtier.txt")
            if rate_seconds:
                rate_axis.plot(
                    rate_seconds,
                    rates,
                    color=line_color,
                    linewidth=1.2,
                    linestyle="--",
                )
                peak = max(peak, max(rates))
        for slo in slo_values:
            axis.axhline(slo, color="red", linewidth=1.2, zorder=0)
        axis.set_title(name)
        axis.set_xlabel("time (s)")
        axis.grid(True, alpha=0.3)
    for axis in flat[len(sideloads) :]:
        axis.set_visible(False)
    if peak:
        for rate_axis in rate_axes:
            rate_axis.set_ylim(0, peak * 1.15)
    for row_index, row in enumerate(axes):
        row[0].set_ylabel("p99 latency (µs)")
        last = min(columns, len(sideloads) - row_index * columns) - 1
        if last >= 0:
            rate_axes[row_index * columns + last].set_ylabel("requests/s")
    handles = [
        Line2D([0], [0], color=color(sched, index), linewidth=2, label=sched)
        for index, sched in enumerate(schedulers)
    ]
    handles.append(
        Line2D([0], [0], color="black", linewidth=1.2, linestyle="--", label="requests/s")
    )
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
    figure.suptitle("Memcached p99 and requests/s")
    figure.legend(
        handles=handles,
        loc="center left",
        bbox_to_anchor=(1.0, 0.5),
        frameon=False,
    )
    figure.tight_layout()
    dest = graphs_dir(results) / "p99_overlay.png"
    figure.savefig(dest, bbox_inches="tight")
    plt.close(figure)
    return dest
