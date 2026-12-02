#!/usr/bin/env python3
"""One table per workload: scheduler, policy config, throughput, sideload throughput, highest p99.

The p99 cell is red when that peak reaches the run's SLO, and green when it stays under.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "slo-aware" / "data"))

import yaml
from plot_memcached import parse_latency
from summarize import parse_gapbs, parse_memtier, parse_stress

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
            grouped[workload],
            key=lambda row: (
                _violates_slo(row),
                row["sideload_throughput"] is None,
                -(row["sideload_throughput"] or 0.0),
                -row["throughput"],
            ),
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
    sideload_kind, sideload_throughput = _sideload_throughput(directory, document)
    return {
        "sched": str(experiment.get("sched") or directory.name),
        "config": _config_text(experiment),
        "throughput": float(throughput),
        "sideload_kind": sideload_kind,
        "sideload_throughput": sideload_throughput,
        "p99": peak,
        "slo": None if slo is None else float(slo),
        "workload": _workload(document, directory),
    }


def _sideload_throughput(directory, document):
    stress_cfg = document.get("stress-ng") or {}
    stress_path = directory / "stress-ng.txt"
    if (stress_cfg.get("enabled") or stress_path.is_file()) and stress_path.is_file():
        return "stress-ng", parse_stress(stress_path).get("bogo_ops_per_s")
    gapbs_cfg = document.get("gapbs") or {}
    gapbs_path = directory / "gapbs.txt"
    if (gapbs_cfg.get("enabled") or gapbs_path.is_file()) and gapbs_path.is_file():
        return "gapbs", parse_gapbs(gapbs_path).get("trials_per_second")
    return None, None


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
    util = raw.get("utilization") or {}
    parts = []
    if "cooldown-ms" in shed:
        parts.append(f"cooldown {shed['cooldown-ms']}")
    if "stop-at-p99-above-ms" in shed:
        parts.append(f"stop {shed['stop-at-p99-above-ms']}")
    if "max-util-pct" in shed:
        parts.append(f"util {shed['max-util-pct']}%")
    if "add-core-every-x-ms" in rise:
        parts.append(f"rise {rise['add-core-every-x-ms']}")
    if "add-core-if-over" in util:
        parts.append(f"add-core-if-over {util['add-core-if-over']}%")
    if "remove-core-if-below" in util:
        parts.append(f"remove-core-if-below {util['remove-core-if-below']}%")
    if parts:
        return "   ".join(parts)
    return str(experiment.get("name") or "")


def _violates_slo(row):
    return row["slo"] is not None and row["p99"] >= row["slo"]


def _sideload_header(rows):
    kinds = {row["sideload_kind"] for row in rows if row["sideload_kind"] is not None}
    if kinds == {"stress-ng"}:
        return "sideload (bogo ops/s)"
    if kinds == {"gapbs"}:
        return "sideload (trials/s)"
    return "sideload throughput"


def _format_sideload(row):
    value = row["sideload_throughput"]
    if value is None:
        return "-"
    if row["sideload_kind"] == "gapbs":
        return f"{value:,.2f}"
    return f"{value:,.0f}"


def _table(plt, rows, workload, dest):
    slo_values = sorted({row["slo"] for row in rows if row["slo"] is not None})
    slo_label = ", ".join(f"{slo:g}" for slo in slo_values) or "?"
    columns = [
        "scheduler",
        "config",
        "throughput (req/s)",
        _sideload_header(rows),
        "highest p99 (µs)",
    ]
    text = [
        [
            row["sched"],
            row["config"],
            f"{row['throughput']:,.0f}",
            _format_sideload(row),
            f"{row['p99']:,.0f}",
        ]
        for row in rows
    ]
    figure, axis = plt.subplots(figsize=(16, 0.38 * len(rows) + 1.2))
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
    for column, width in enumerate((0.12, 0.40, 0.16, 0.17, 0.15)):
        for row_index in range(len(rows) + 1):
            table[row_index, column].set_width(width)
    for index, row in enumerate(rows, start=1):
        violates = _violates_slo(row)
        cell = table[index, 4]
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
