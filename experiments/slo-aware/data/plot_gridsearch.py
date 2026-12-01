#!/usr/bin/env python3
"""One table per workload: scheduler, policy config, throughput, highest p99.

The p99 cell is red when that peak reaches the run's SLO, and green when it stays under.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import yaml
from data.plot_memcached import parse_latency
from data.summarize import parse_memtier

_RED = "#f4c7c3"
_GREEN = "#b7e1cd"
_RED_TEXT = "#a50e0e"
_GREEN_TEXT = "#0d652d"


def plot(results):
    """Write graphs/gridsearch-<workload>.png under `results`. Return those paths."""
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    results = Path(results)
    grouped = {}
    for directory in _run_dirs(results):
        row = _row(directory)
        if row is None:
            continue
        grouped.setdefault(row["workload"], []).append(row)
    if not grouped:
        raise SystemExit(f"no finished runs with memtier.txt in {results}")

    dest_dir = results / "graphs"
    dest_dir.mkdir(parents=True, exist_ok=True)
    written = []
    for workload in sorted(grouped):
        rows = sorted(
            grouped[workload], key=lambda row: (row["sched"], -row["throughput"])
        )
        dest = dest_dir / f"gridsearch-{workload}.png"
        _table(plt, rows, workload, dest)
        written.append(dest)
    return written


def _run_dirs(results):
    if (results / "memtier.txt").is_file():
        return [results]
    return sorted(
        path for path in results.iterdir() if (path / "memtier.txt").is_file()
    )


def _row(directory):
    config_path = directory / "config.yaml"
    if not config_path.is_file():
        return None
    document = yaml.safe_load(config_path.read_text()) or {}
    experiment = document.get("experiment") or {}
    try:
        _seconds, latency = parse_latency(directory / "memtier.txt")
        memtier = parse_memtier(directory / "memtier.txt")
    except SystemExit:
        return None
    totals = memtier.get("totals") or {}
    throughput = totals.get("ops_per_s")
    if throughput is None or not latency["p99"]:
        return None
    slo = experiment.get("slo-us")
    peak = max(latency["p99"])
    return {
        "sched": str(experiment.get("sched") or directory.name),
        "config": _config_text(experiment),
        "throughput": float(throughput),
        "p99": peak,
        "slo": None if slo is None else float(slo),
        "workload": _workload(document, directory),
    }


def _workload(document, directory):
    stress = document.get("stress-ng") or {}
    if stress.get("enabled"):
        return str(stress.get("workload") or directory.name)
    gapbs = document.get("gapbs") or {}
    if gapbs.get("enabled"):
        return str(gapbs.get("workload") or directory.name)
    return directory.name


def _config_text(experiment):
    raw = experiment.get("config") or {}
    shed = raw.get("shedding") or {}
    rise = raw.get("rise") or {}
    parts = []
    if "cooldown-ms" in shed:
        parts.append(f"cooldown {shed['cooldown-ms']}")
    if "stop-at-p99-above-ms" in shed:
        parts.append(f"stop {shed['stop-at-p99-above-ms']}")
    if "max-util-pct" in shed:
        parts.append(f"util {shed['max-util-pct']}%")
    if "add-core-every-x-ms" in rise:
        parts.append(f"rise {rise['add-core-every-x-ms']}")
    if parts:
        return "   ".join(parts)
    return str(experiment.get("name") or "")


def _table(plt, rows, workload, dest):
    slo_values = sorted({row["slo"] for row in rows if row["slo"] is not None})
    slo_label = ", ".join(f"{slo:g}" for slo in slo_values) or "?"
    columns = ["scheduler", "config", "throughput (req/s)", "highest p99 (µs)"]
    text = [
        [
            row["sched"],
            row["config"],
            f"{row['throughput']:,.0f}",
            f"{row['p99']:,.0f}",
        ]
        for row in rows
    ]
    figure, axis = plt.subplots(figsize=(14, 0.38 * len(rows) + 1.2))
    axis.axis("off")
    axis.set_title(
        f"{workload} — SLO {slo_label} µs",
        loc="left",
        fontsize=13,
        pad=12,
    )
    table = axis.table(cellText=text, colLabels=columns, loc="center", cellLoc="left")
    table.auto_set_font_size(False)
    table.set_fontsize(9)
    table.scale(1, 1.35)
    for column, width in enumerate((0.14, 0.48, 0.2, 0.18)):
        for row_index in range(len(rows) + 1):
            table[row_index, column].set_width(width)
    for index, row in enumerate(rows, start=1):
        violates = row["slo"] is not None and row["p99"] >= row["slo"]
        cell = table[index, 3]
        cell.set_facecolor(_RED if violates else _GREEN)
        cell.set_text_props(color=_RED_TEXT if violates else _GREEN_TEXT)
    for column in range(len(columns)):
        header = table[0, column]
        header.set_facecolor("#f1f3f4")
        header.set_text_props(weight="bold")
    figure.tight_layout()
    figure.savefig(dest, bbox_inches="tight")
    plt.close(figure)


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} results-dir")
    for dest in plot(Path(sys.argv[1])):
        print(dest)


if __name__ == "__main__":
    main()
