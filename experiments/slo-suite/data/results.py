"""Read one slo-suite results folder into comparable runs."""

import json
from pathlib import Path

SIDELOADS = (
    "bc",
    "bfs",
    "cc_sv",
    "cc",
    "pr_spmv",
    "pr",
    "sssp",
    "tc",
    "prime",
    "matrixprod",
)
SCHEDULERS = ("linux", "linux-static", "simple", "dyn-1", "dyn-2")
COLORS = {
    "linux": "#1f77b4",
    "linux-static": "#ff7f0e",
    "simple": "#2ca02c",
    # same colors as data/plot_label.py's legend
    "dyn-1": "#2ca02c",
    "dyn-1 (no p99 sampling)": "#1f77b4",
    "dyn-2": "#d62728",
}


def graphs_dir(results):
    dest = Path(results) / "graphs"
    dest.mkdir(parents=True, exist_ok=True)
    return dest


def load_runs(results):
    results = Path(results)
    if not results.is_dir():
        raise SystemExit(f"no results in {results}")
    runs = []
    for path in sorted(results.glob("*/metrics.json")):
        rows = json.loads(path.read_text())
        if not rows:
            continue
        row = rows[0]
        config = row.get("config") or {}
        experiment = config.get("experiment") or {}
        gapbs = config.get("gapbs") or {}
        stress = config.get("stress-ng") or {}
        totals = (row.get("memtier") or {}).get("totals") or {}
        p99_ms = totals.get("p99_latency_ms")
        if stress.get("enabled"):
            sideload = stress.get("workload") or path.parent.name
            kind = "stress-ng"
        else:
            sideload = gapbs.get("workload") or path.parent.name
            kind = "gapbs"
        runs.append(
            {
                "dir": path.parent,
                "sched": experiment.get("sched") or path.parent.name,
                "sideload": sideload,
                "kind": kind,
                "slo_us": experiment.get("slo-us"),
                "p99_us": None if p99_ms is None else p99_ms * 1000,
                "trials_per_second": (row.get("gapbs") or {}).get("trials_per_second"),
                "bogo_ops_per_s": (row.get("stress-ng") or {}).get("bogo_ops_per_s"),
            }
        )
    if not runs:
        raise SystemExit(f"no metrics.json under {results}")
    return runs


def order(values, preferred):
    present = list(dict.fromkeys(values))
    ordered = [item for item in preferred if item in present]
    ordered.extend(sorted(set(present) - set(ordered)))
    return ordered


def color(sched, index):
    if sched in COLORS:
        return COLORS[sched]
    return f"C{index % 10}"
