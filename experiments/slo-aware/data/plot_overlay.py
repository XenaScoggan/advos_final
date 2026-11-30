#!/usr/bin/env python3
"""Requests/s, p99, and memcached CPUs on one timeline.

CPU is drawn for dyn-1 and linux-static. Other schedulers share the cores
without a recorded memcached assignment, so that series is left off.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from data.plot_cpus import align_to_memtier, constant_series, parse_cpus
from data.plot_memcached import parse_latency
from data.plot_memtier import parse_throughput


def plot(memtier, dest, slo_us, label="", cpu=None, cores=None):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    rate_seconds, rates = parse_throughput(memtier)
    latency_seconds, latency = parse_latency(memtier)
    figure, rate_axis = plt.subplots(figsize=(12, 5))
    latency_axis = rate_axis.twinx()
    drawn = rate_axis.plot(rate_seconds, rates, color="C0", label="requests/s")
    drawn += latency_axis.plot(latency_seconds, latency["p99"], color="C2", label="p99")
    drawn.append(
        latency_axis.axhline(
            slo_us, color="red", linewidth=1.2, label=f"SLO {slo_us:g} µs"
        )
    )
    rate_axis.set_xlabel("time (s)")
    rate_axis.set_ylabel("requests/s", color="C0")
    latency_axis.set_ylabel("p99 (µs)", color="C2")
    latency_axis.set_ylim(0, max(max(latency["p99"]), slo_us) * 1.15)
    if cpu is not None:
        cpu_axis = rate_axis.twinx()
        cpu_axis.spines["right"].set_position(("outward", 60))
        drawn += cpu_axis.step(
            cpu[0], cpu[1], where="post", color="black", label="memcached CPUs"
        )
        cpu_axis.set_ylabel("memcached CPUs")
        # Same scale on every scheduler: 0 through the cores under test.
        if isinstance(cores, int) and not isinstance(cores, bool) and cores > 0:
            top = cores
        else:
            top = max(cpu[1])
        cpu_axis.set_ylim(0, top)
        cpu_axis.set_yticks(range(top + 1))
    _mark_first_violation(
        rate_axis,
        latency_axis,
        rate_seconds,
        rates,
        latency_seconds,
        latency["p99"],
        slo_us,
    )
    rate_axis.set_title(f"Load, p99, CPUs - {label}")
    rate_axis.grid(True, alpha=0.3)
    figure.tight_layout()
    # One row, just under the xlabel.
    legend = rate_axis.legend(
        drawn,
        [line.get_label() for line in drawn],
        loc="upper center",
        bbox_to_anchor=(0.5, -0.15),
        ncol=len(drawn),
        frameon=False,
        borderaxespad=0,
    )
    figure.savefig(dest, bbox_extra_artists=(legend,), bbox_inches="tight")
    plt.close(figure)


def _mark_first_violation(
    rate_axis, latency_axis, rate_seconds, rates, latency_seconds, p99, slo_us
):
    """Mark the first second whose p99 reaches the SLO, labeled with that second's rate."""
    by_second = dict(zip(rate_seconds, rates))
    for second, value in zip(latency_seconds, p99):
        if value < slo_us or second not in by_second:
            continue
        rate = by_second[second]
        rate_axis.axvline(second, color="red", linestyle=":", linewidth=1)
        latency_axis.plot(second, value, "o", color="red", markersize=6, zorder=5)
        span = (rate_seconds[-1] - rate_seconds[0]) or 1
        text_x = -70 if second > rate_seconds[0] + 0.65 * span else 10
        latency_axis.annotate(
            f"1st violation at {rate:,.0f} reqs/s",
            xy=(second, value),
            xytext=(text_x, 28),
            textcoords="offset points",
            color="red",
            fontsize=9,
        )
        return


def cpu_series(sched, directory, end, memcached_cores=None):
    """CPUs on the memtier clock. None unless the scheduler pins memcached."""
    directory = Path(directory)
    if sched.startswith("dyn-"):
        seconds, counts, p99s = parse_cpus(directory / f"scx_{sched}.txt")
        latency_seconds, latency = parse_latency(directory / "memtier.txt")
        return align_to_memtier(
            seconds, counts, p99s, latency_seconds, latency["p99"], end
        )
    if sched in ("linux-static", "custom_static"):
        if not isinstance(memcached_cores, int) or isinstance(memcached_cores, bool):
            raise SystemExit(f"{sched} overlay needs memcached-cores")
        return constant_series(memcached_cores, end)
    return None


def main():
    if len(sys.argv) not in (4, 5):
        raise SystemExit(f"usage: {sys.argv[0]} memtier.txt overlay.png slo-us [label]")
    label = sys.argv[4] if len(sys.argv) == 5 else ""
    plot(Path(sys.argv[1]), Path(sys.argv[2]), float(sys.argv[3]), label)


if __name__ == "__main__":
    main()
