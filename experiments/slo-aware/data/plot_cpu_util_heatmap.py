#!/usr/bin/env python3
"""Heatmap of per-core utilization over time. Light means idle."""

import sys
from datetime import datetime
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from data.plot_perf_stat import parse_perf_stat


def _seconds(stamp):
    for fmt in ("%I:%M:%S %p", "%H:%M:%S"):
        try:
            parsed = datetime.strptime(stamp, fmt)
        except ValueError:
            continue
        return parsed.hour * 3600 + parsed.minute * 60 + parsed.second
    raise ValueError(f"unrecognized mpstat timestamp {stamp!r}")


def _samples(path):
    """Elapsed seconds, CPU ids, and utilization (100 - idle) for each."""
    columns = None
    time_tokens = None
    rows = {}
    order = []
    for raw in Path(path).read_text().splitlines():
        parts = raw.split()
        if not parts or parts[0].startswith("Linux"):
            continue
        if "CPU" in parts and any(part.startswith("%") for part in parts):
            cpu_at = parts.index("CPU")
            columns = {
                name[1:]: index
                for index, name in enumerate(parts)
                if name.startswith("%")
            }
            time_tokens = cpu_at
            continue
        if columns is None or parts[0] == "Average:" or len(parts) <= time_tokens:
            continue
        if columns["idle"] >= len(parts):
            continue
        cpu = parts[time_tokens]
        if not cpu.isdigit():
            continue
        stamp = " ".join(parts[:time_tokens])
        if stamp not in rows:
            rows[stamp] = {}
            order.append(stamp)
        rows[stamp][int(cpu)] = 100 - float(parts[columns["idle"]])
    if not order:
        raise SystemExit(f"no per-CPU rows in {path}")
    cpus = sorted({cpu for sample in rows.values() for cpu in sample})
    elapsed = []
    origin = None
    previous = None
    for stamp in order:
        now = _seconds(stamp)
        if origin is None:
            origin = now
            previous = now
        elif now < previous:
            origin -= 24 * 3600
        previous = now
        elapsed.append(now - origin)
    matrix = [[rows[stamp].get(cpu, 0.0) for stamp in order] for cpu in cpus]
    return elapsed, cpus, matrix


def _cpu_times(directory):
    """Cumulative CPU seconds from perf task-clock, memcached then the sideload."""
    found = []
    memcached = directory / "perf-stat-memcached.txt"
    if memcached.is_file():
        counters, _elapsed = parse_perf_stat(memcached)
        found.append(("memcached", counters["task-clock"] / 1000))
    for name in ("gapbs", "stress-ng"):
        path = directory / f"perf-stat-{name}.txt"
        if not path.is_file():
            continue
        counters, _elapsed = parse_perf_stat(path)
        found.append((f"sideload ({name})", counters["task-clock"] / 1000))
    return found


def plot(path, dest, label=""):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    elapsed, cpus, matrix = _samples(path)
    span = elapsed[-1] - elapsed[0] if len(elapsed) > 1 else 1
    figure, axis = plt.subplots(figsize=(10, max(3.2, 0.38 * len(cpus) + 1.4)))
    image = axis.imshow(
        matrix,
        aspect="auto",
        origin="upper",
        cmap="Blues",
        vmin=0,
        vmax=100,
        interpolation="nearest",
        extent=(elapsed[0], elapsed[0] + span, len(cpus) - 0.5, -0.5),
    )
    axis.set_yticks(range(len(cpus)))
    axis.set_yticklabels(cpus)
    axis.set_xlabel("time (s)")
    axis.set_ylabel("core")
    axis.set_title(f"CPU utilization - {label}")
    figure.colorbar(image, ax=axis, label="% busy", pad=0.02)
    times = _cpu_times(Path(path).parent)
    extra = ()
    if times:
        caption = "cumulative CPU time: " + ", ".join(
            f"{name} {seconds:,.1f} s" for name, seconds in times
        )
        # One row, just under the xlabel.
        note = axis.text(
            0.5,
            -0.16,
            caption,
            transform=axis.transAxes,
            ha="center",
            va="top",
            fontsize=10,
        )
        extra = (note,)
    figure.tight_layout()
    figure.savefig(dest, bbox_extra_artists=extra, bbox_inches="tight")
    plt.close(figure)


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit(f"usage: {sys.argv[0]} mpstat.txt [cpu-util.png]")
    source = Path(sys.argv[1])
    dest = Path(sys.argv[2]) if len(sys.argv) == 3 else source.with_name("cpu-util.png")
    plot(source, dest)


if __name__ == "__main__":
    main()
