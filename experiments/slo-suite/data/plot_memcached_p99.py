"""Memcached p99 for each sideload, one panel per scheduler, with the SLO."""

from pathlib import Path

from data.results import SCHEDULERS, SIDELOADS, color, graphs_dir, load_runs, order


def plot(results):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    results = Path(results)
    runs = load_runs(results)
    schedulers = order((run["sched"] for run in runs), SCHEDULERS)
    sideloads = order((run["sideload"] for run in runs), SIDELOADS)
    by_sched = {}
    for run in runs:
        by_sched.setdefault(run["sched"], {})[run["sideload"]] = run["p99_us"]
    slo_values = sorted({run["slo_us"] for run in runs if run["slo_us"] is not None})

    figure, axes = plt.subplots(
        1, len(schedulers), figsize=(4.2 * len(schedulers), 4.5), sharey=True
    )
    if len(schedulers) == 1:
        axes = [axes]
    positions = list(range(len(sideloads)))
    for index, (axis, sched) in enumerate(zip(axes, schedulers)):
        heights = [by_sched.get(sched, {}).get(name) for name in sideloads]
        axis.bar(positions, heights, color=color(sched, index))
        for slo in slo_values:
            axis.axhline(slo, color="red", linewidth=1.5, label=f"SLO {slo:g} µs")
        axis.set_title(sched)
        axis.set_xticks(positions, sideloads, rotation=40, ha="right")
        axis.set_yscale("log")
        axis.grid(True, axis="y", alpha=0.3)
        axis.legend(loc="upper right")
    axes[0].set_ylabel("p99 latency (µs)")
    figure.suptitle("Memcached p99")
    figure.tight_layout()
    dest = graphs_dir(results) / "memcached-p99.png"
    figure.savefig(dest)
    plt.close(figure)
    return dest
