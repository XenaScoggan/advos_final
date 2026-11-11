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
        "sched_stat_wait": int(counters["sched_sched_stat_wait"])
        if "sched_sched_stat_wait" in counters
        else None,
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


def parse_memtier(path):
    text = Path(path).read_text()
    threads = re.search(r"^(\d+)\s+Threads", text, re.MULTILINE)
    connections = re.search(r"^(\d+)\s+Connections per thread", text, re.MULTILINE)
    seconds = re.search(r"^(\d+)\s+Seconds", text, re.MULTILINE)
    row = re.compile(
        r"^(Sets|Gets|Waits|Totals)\s+(\S+)\s+(\S+)\s+(\S+)\s+"
        r"(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)",
        re.MULTILINE,
    )
    stats = {}
    for match in row.finditer(text):
        stats[match.group(1).lower()] = _stat_row(match)
    if "totals" not in stats:
        raise SystemExit(f"no memtier ALL STATS table in {path}")
    return {
        "threads": int(threads.group(1)) if threads else None,
        "connections_per_thread": int(connections.group(1)) if connections else None,
        "seconds": int(seconds.group(1)) if seconds else None,
        **stats,
    }


def parse_gapbs(path):
    """Trial lines that reached the log. The mean is the per-trial rate."""
    times = []
    for line in Path(path).read_text(errors="replace").splitlines():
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
    return {
        "trials_logged": len(times),
        "mean_trial_time_s": round(mean, 5),
        "trials_per_second": round(1 / mean, 2),
    }


def _perf_stats(directory):
    stats = {}
    for name in ("memcached", "gapbs"):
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
    return [row]


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} result-dir")
    directory = Path(sys.argv[1])
    destination = directory / "metrics.json"
    destination.write_text(json.dumps(summarize(directory), indent=2) + "\n")


if __name__ == "__main__":
    main()
