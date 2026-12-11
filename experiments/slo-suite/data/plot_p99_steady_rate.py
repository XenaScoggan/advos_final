"""Highest p99 during each steady request rate. One panel per workload."""

import re
from pathlib import Path

from data.results import SCHEDULERS, SIDELOADS, color, graphs_dir, load_runs, order

# memtier --realtime-latencies, one completed second. Latency is in milliseconds.
_STEP = re.compile(r"^# step\b.*\brequested=(\d+)")
_INST = re.compile(
    r"\[RUN #\d+\s+[\d.]+%\s+\d+s\] latency \[inst\s*\] n=\S+"
    r"\s+p50\s+[\d.]+\*?"
    r"\s+p95\s+[\d.]+\*?"
    r"\s+p99\s+([\d.]+)\*?"
)


def _peaks(path):
    """Requested requests/s and the worst instantaneous p99, in microseconds, of that step."""
    rate = None
    worst = None
    peaks = []

    def finish():
        nonlocal worst
        if rate is not None and worst is not None:
            peaks.append((rate, worst))
        worst = None

    for line in Path(path).read_text(errors="replace").splitlines():
        step = _STEP.match(line)
        if step:
            finish()
            rate = int(step.group(1))
            continue
        match = _INST.search(line)
        if match is None or rate is None:
            continue
        p99 = float(match.group(1)) * 1000
        worst = p99 if worst is None else max(worst, p99)
    finish()
    return peaks


def plot(results):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.ticker import FuncFormatter

    rate_label = FuncFormatter(lambda value, _pos: f"{value / 1000:.0f}k")

    results = Path(results)
    runs = load_runs(results)
    schedulers = order((run["sched"] for run in runs), SCHEDULERS)
    sideloads = order((run["sideload"] for run in runs), SIDELOADS)
    slo_values = sorted({run["slo_us"] for run in runs if run["slo_us"] is not None})
    by_load = {}
    for run in runs:
        by_load.setdefault(run["sideload"], []).append(run)

    columns = min(2, len(sideloads)) or 1
    rows = (len(sideloads) + columns - 1) // columns
    figure, axes = plt.subplots(
        rows,
        columns,
        figsize=(5.2 * columns, 4.4 * rows),
        sharex=True,
        sharey=True,
        squeeze=False,
    )
    flat = axes.ravel()
    for axis, name in zip(flat, sideloads):
        panel_runs = sorted(
            by_load.get(name, []),
            key=lambda run: schedulers.index(run["sched"]),
        )
        for run in panel_runs:
            peaks = _peaks(run["dir"] / "memtier.txt")
            if not peaks:
                continue
            sched = run["sched"]
            index = schedulers.index(sched)
            rates = [rate for rate, _p99 in peaks]
            p99s = [p99 for _rate, p99 in peaks]

            slo = (
                run["slo_us"]
                if run["slo_us"] is not None
                else (slo_values[0] if slo_values else None)
            )
            violation = (
                next(((rate, p99) for rate, p99 in peaks if p99 > slo), None)
                if slo is not None
                else None
            )
            if violation is not None:
                label = f"{sched} ({violation[0] / 1000:g}k req/s)"
            elif slo is not None:
                label = f"{sched} (no break)"
            else:
                label = sched

            axis.plot(
                rates,
                p99s,
                color=color(sched, index),
                marker="o",
                markersize=3.5,
                linewidth=1.4,
                label=label,
            )

            if violation is not None:
                rate, p99 = violation
                axis.axvline(
                    rate,
                    color="red",
                    linestyle="--",
                    linewidth=1.0,
                    alpha=0.8,
                )
                axis.annotate(
                    f"{rate / 1000:g}k req/s",
                    xy=(rate, p99),
                    xytext=(5, 8),
                    textcoords="offset points",
                    fontsize=8,
                    color="red",
                    rotation=90,
                    va="bottom",
                )

        for slo in slo_values:
            axis.axhline(
                slo,
                color="red",
                linewidth=1.2,
                zorder=0,
                label=f"SLO {slo:g} µs",
            )
        axis.set_title(name)
        axis.set_xlabel("steady request rate (requests/s)")
        axis.xaxis.set_major_formatter(rate_label)
        axis.grid(True, alpha=0.3)
        axis.legend(loc="best", fontsize=8, framealpha=0.85)
    for axis in flat[len(sideloads) :]:
        axis.set_visible(False)
    for row in axes:
        row[0].set_ylabel("highest p99 (µs)")
    figure.suptitle("Highest p99 at each steady request rate")
    figure.tight_layout()
    dest = graphs_dir(results) / "p99-steady-rate.png"
    figure.savefig(dest, bbox_inches="tight")
    plt.close(figure)
    return dest
