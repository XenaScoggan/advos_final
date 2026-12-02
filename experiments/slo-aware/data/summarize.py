#!/usr/bin/env python3
"""Turn one slo-aware result directory into metrics.json."""

import json
import re
import sys
from pathlib import Path

import yaml


def _number(token):
    if token == "---":
        return None
    return float(token.replace(",", ""))


def _perf_counters(text):
    counters = {}
    for line in text.splitlines():
        match = re.match(
            r"\s*([\d,\.]+)\s+(?:msec\s+)?([A-Za-z][A-Za-z0-9_:-]*)",
            line,
        )
        if match is None:
            continue
        name = match.group(2).replace("-", "_").replace(":", "_")
        counters[name] = _number(match.group(1))
    return counters


def parse_perf_stat(path):
    text = Path(path).read_text()
    command = re.search(r"Performance counter stats for '([^']*)'", text)
    counters = _perf_counters(text)
    elapsed = re.search(r"([\d.]+) seconds time elapsed", text)
    user = re.search(r"([\d.]+) seconds user", text)
    sys_time = re.search(r"([\d.]+) seconds sys", text)
    if "task_clock" not in counters or elapsed is None:
        raise SystemExit(f"no perf stat counters in {path}")
    cycles = counters.get("cycles")
    instructions = counters.get("instructions")
    ipc = None
    if cycles and instructions:
        ipc = round(instructions / cycles, 3)
    l2_accesses = counters.get("l2_cache_accesses_from_dc_misses")
    l2_misses = counters.get("l2_cache_misses_from_dc_misses")
    l2_miss_ratio = None
    if l2_accesses and l2_misses is not None:
        l2_miss_ratio = round(l2_misses / l2_accesses, 3)
    return {
        "command": command.group(1) if command else None,
        "task_clock_ms": counters["task_clock"],
        "context_switches": int(counters.get("context_switches", 0)),
        "cpu_migrations": int(counters.get("cpu_migrations", 0)),
        "page_faults": int(counters.get("page_faults", 0)),
        "cycles": int(cycles) if cycles is not None else None,
        "instructions": int(instructions) if instructions is not None else None,
        "ipc": ipc,
        "cache_misses": int(counters["cache_misses"])
        if "cache_misses" in counters
        else None,
        "l2_accesses_from_dc_misses": int(l2_accesses)
        if l2_accesses is not None
        else None,
        "l2_misses_from_dc_misses": int(l2_misses) if l2_misses is not None else None,
        "l2_miss_ratio": l2_miss_ratio,
        "time_elapsed_s": float(elapsed.group(1)),
        "user_s": float(user.group(1)) if user else None,
        "sys_s": float(sys_time.group(1)) if sys_time else None,
    }


MPSTAT_FIELDS = ("usr", "nice", "sys", "iowait", "irq", "soft", "idle")


def parse_mpstat_avg(path):
    """Average % time in each state across the CPUs recorded in an mpstat log."""
    columns = None
    time_tokens = None
    totals = {name: 0.0 for name in MPSTAT_FIELDS}
    cpus = set()
    samples = 0
    intervals = set()

    for raw in Path(path).read_text().splitlines():
        parts = raw.split()
        if not parts or parts[0].startswith("Linux") or parts[0] == "Average:":
            continue
        if "CPU" in parts and any(part.startswith("%") for part in parts):
            cpu_at = parts.index("CPU")
            columns = {}
            for index, name in enumerate(parts):
                if name.startswith("%"):
                    columns[name[1:]] = index
            time_tokens = cpu_at
            continue
        if columns is None or len(parts) <= time_tokens:
            continue
        if any(columns[name] >= len(parts) for name in MPSTAT_FIELDS):
            continue
        cpu = parts[time_tokens]
        if cpu == "all" or not cpu.isdigit():
            continue
        cpus.add(int(cpu))
        intervals.add(" ".join(parts[:time_tokens]))
        samples += 1
        for name in MPSTAT_FIELDS:
            totals[name] += float(parts[columns[name]])

    if samples == 0:
        raise SystemExit(f"no per-CPU mpstat rows in {path}")
    averages = {name: round(totals[name] / samples, 2) for name in MPSTAT_FIELDS}
    return {
        "cpus": sorted(cpus),
        "intervals": len(intervals),
        **averages,
    }


def _stat_row(match):
    return {
        "ops_per_s": _number(match.group(2)),
        "hits_per_s": _number(match.group(3)),
        "misses_per_s": _number(match.group(4)),
        "avg_latency_ms": _number(match.group(5)),
        "p50_latency_ms": _number(match.group(6)),
        "p99_latency_ms": _number(match.group(7)),
        "p99_9_latency_ms": _number(match.group(8)),
        "kb_per_s": _number(match.group(9)),
    }


_STEP = re.compile(r"^# step seconds=(\d+) processes=(\d+)\b.*$", re.MULTILINE)
_ROW = re.compile(
    r"^(Sets|Gets|Waits|Totals)\s+(\S+)\s+(\S+)\s+(\S+)\s+"
    r"(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)",
    re.MULTILINE,
)
_RATE_FIELDS = ("ops_per_s", "hits_per_s", "misses_per_s", "kb_per_s")
_LATENCY_FIELDS = (
    "avg_latency_ms",
    "p50_latency_ms",
    "p99_latency_ms",
    "p99_9_latency_ms",
)


def _tables(text):
    tables = []
    for part in text.split("ALL STATS")[1:]:
        stats = {}
        for match in _ROW.finditer(part):
            stats[match.group(1).lower()] = _stat_row(match)
        if "totals" in stats:
            tables.append(stats)
    return tables


def _merge_concurrent(tables):
    """Sum rates across memtiers that ran together. Latency keeps the worst."""
    names = set()
    for table in tables:
        names.update(table)
    merged = {}
    for name in names:
        rows = [table[name] for table in tables if name in table]
        row = {}
        for field in _RATE_FIELDS:
            values = [item[field] for item in rows if item[field] is not None]
            row[field] = sum(values) if values else None
        for field in _LATENCY_FIELDS:
            values = [item[field] for item in rows if item[field] is not None]
            row[field] = max(values) if values else None
        merged[name] = row
    return merged


def _merge_steps(steps):
    """Time-weighted rates across sequential steps. Latency keeps the worst."""
    names = set()
    for step in steps:
        names.update(step["stats"])
    seconds = sum(step["seconds"] for step in steps)
    merged = {}
    for name in names:
        row = {}
        for field in _RATE_FIELDS:
            total = 0.0
            for step in steps:
                stats = step["stats"].get(name)
                value = 0.0 if stats is None or stats[field] is None else stats[field]
                total += value * step["seconds"]
            row[field] = total / seconds
        for field in _LATENCY_FIELDS:
            values = [
                step["stats"][name][field]
                for step in steps
                if name in step["stats"] and step["stats"][name][field] is not None
            ]
            row[field] = max(values) if values else None
        merged[name] = row
    return seconds, merged


def parse_memtier(path):
    text = Path(path).read_text()
    threads = re.search(r"^(\d+)\s+Threads", text, re.MULTILINE)
    connections = re.search(r"^(\d+)\s+Connections per thread", text, re.MULTILINE)
    banners = list(_STEP.finditer(text))
    if not banners:
        seconds = re.search(r"^(\d+)\s+Seconds", text, re.MULTILINE)
        stats = {}
        for match in _ROW.finditer(text):
            stats[match.group(1).lower()] = _stat_row(match)
        if "totals" not in stats:
            raise SystemExit(f"no memtier ALL STATS table in {path}")
        return {
            "threads": int(threads.group(1)) if threads else None,
            "connections_per_thread": int(connections.group(1)) if connections else None,
            "seconds": int(seconds.group(1)) if seconds else None,
            **stats,
        }
    steps = []
    for index, banner in enumerate(banners):
        end = banners[index + 1].start() if index + 1 < len(banners) else len(text)
        tables = _tables(text[banner.end() : end])
        processes = int(banner.group(2))
        if processes and not tables:
            raise SystemExit(f"no memtier ALL STATS table in {path}")
        steps.append(
            {
                "seconds": int(banner.group(1)),
                "processes": processes,
                "stats": _merge_concurrent(tables) if tables else {},
            }
        )
    if len(steps) == 1:
        seconds = steps[0]["seconds"]
        stats = steps[0]["stats"]
    else:
        seconds, stats = _merge_steps(steps)
    if "totals" not in stats:
        raise SystemExit(f"no memtier ALL STATS table in {path}")
    return {
        "threads": int(threads.group(1)) if threads else None,
        "connections_per_thread": int(connections.group(1)) if connections else None,
        "seconds": seconds,
        "steps": len(steps),
        **stats,
    }


def parse_stress(path):
    """Sum of each worker's real-time Bogo ops/s. That is the sideload rate."""
    ops = []
    rates = []
    for line in Path(path).read_text(errors="replace").splitlines():
        key, _, value = line.strip().partition(":")
        if key == "bogo-ops":
            ops.append(int(value))
        elif key == "bogo-ops-per-second-real-time":
            rates.append(float(value))
    if not rates:
        return {"workers": 0, "bogo_ops": None, "bogo_ops_per_s": None}
    return {
        "workers": len(rates),
        "bogo_ops": sum(ops),
        "bogo_ops_per_s": round(sum(rates), 2),
    }


def parse_gapbs(path):
    """Trial lines that reached the log. The mean is the per-trial rate."""
    times = []
    elapsed = None
    for line in Path(path).read_text(errors="replace").splitlines():
        if line.startswith("# ") and "elapsed_s=" in line:
            for part in line.split():
                if part.startswith("elapsed_s="):
                    elapsed = float(part.split("=", 1)[1])
            continue
        if not line.startswith("Trial Time:"):
            continue
        times.append(float(line.split()[-1]))
    if not times:
        return {
            "trials_logged": 0,
            "mean_trial_time_s": None,
            "trials_per_second": None,
        }
    mean = sum(times) / len(times)
    if elapsed:
        rate = 0.0 if elapsed <= 0 else len(times) / elapsed
    else:
        rate = 1 / mean
    return {
        "trials_logged": len(times),
        "mean_trial_time_s": round(mean, 5),
        "trials_per_second": round(rate, 2),
    }


def _perf_stats(directory):
    stats = {}
    for name in ("memcached", "gapbs", "stress-ng"):
        path = directory / f"perf-stat-{name}.txt"
        if path.exists():
            stats[name] = parse_perf_stat(path)
    if "memcached" not in stats:
        raise SystemExit(f"no perf stat log in {directory}")
    return stats


def _config(directory):
    path = directory / "config.yaml"
    if not path.exists():
        return None
    return yaml.safe_load(path.read_text())


def summarize(result_dir):
    directory = Path(result_dir)
    memtier = directory / "memtier.txt"
    if not memtier.exists():
        raise SystemExit(f"no memtier log in {directory}")
    row = {
        "bench": "memtier",
        "config": _config(directory),
        "memtier": parse_memtier(memtier),
        "perf": _perf_stats(directory),
        "mpstat": parse_mpstat_avg(directory / "mpstat.txt"),
    }
    gapbs = directory / "gapbs.txt"
    if gapbs.exists():
        row["gapbs"] = parse_gapbs(gapbs)
    stress = directory / "stress-ng.txt"
    if stress.exists():
        row["stress-ng"] = parse_stress(stress)
    return [row]


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} result-dir")
    directory = Path(sys.argv[1])
    destination = directory / "metrics.json"
    destination.write_text(json.dumps(summarize(directory), indent=2) + "\n")


if __name__ == "__main__":
    main()
