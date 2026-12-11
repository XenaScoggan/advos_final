"""Sideload throughput for each workload, schedulers side by side.

GAPBS runs are trials per second. stress-ng runs are Bogo ops/s, on their own chart.
"""

from pathlib import Path

from data.results import SCHEDULERS, SIDELOADS, color, graphs_dir, load_runs, order


def plot(results):
    results = Path(results)
    runs = load_runs(results)
    dests = []
    gapbs = [run for run in runs if run["kind"] == "gapbs"]
    stress = [run for run in runs if run["kind"] == "stress-ng"]
    if gapbs:
        dests.append(
            _bars(
                results,
                gapbs,
                "trials_per_second",
                "trials per second",
                "GAPBS throughput",
                "sideload-throughput.png",
            )
        )
    if stress:
        dests.append(
            _bars(
                results,
                stress,
                "bogo_ops_per_s",
                "bogo ops/s",
                "stress-ng throughput",
                "stress-ng-throughput.png",
            )
        )
    return dests


def _bars(results, runs, value, ylabel, title, filename):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    schedulers = order((run["sched"] for run in runs), SCHEDULERS)
    sideloads = order((run["sideload"] for run in runs), SIDELOADS)
    by_sched = {}
    for run in runs:
        by_sched.setdefault(run["sched"], {})[run["sideload"]] = run[value]

    figure, axis = plt.subplots(figsize=(11, 5))
    width = 0.8 / len(schedulers)
    positions = list(range(len(sideloads)))
    for index, sched in enumerate(schedulers):
        offset = (index - (len(schedulers) - 1) / 2) * width
        heights = [by_sched.get(sched, {}).get(name) for name in sideloads]
        bars = axis.bar(
            [pos + offset for pos in positions],
            heights,
            width,
            label=sched,
            color=color(sched, index),
        )
        axis.bar_label(
            bars,
            labels=["" if height is None else f"{height:.2f}" for height in heights],
            padding=4,
            fontsize=12,
            rotation=60,
        )
    finite = [
        height
        for sched in by_sched.values()
        for height in sched.values()
        if isinstance(height, (int, float))
    ]
    if finite:
        axis.set_ylim(0, max(finite) * 1.18)
    axis.set_xticks(positions, sideloads, rotation=40, ha="right")
    axis.set_ylabel(ylabel)
    axis.set_title(title)
    axis.grid(True, axis="y", alpha=0.3)
    axis.legend()
    figure.tight_layout()
    dest = graphs_dir(results) / filename
    figure.savefig(dest)
    plt.close(figure)
    return dest
