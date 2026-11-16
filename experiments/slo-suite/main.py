#!/usr/bin/env python3

import argparse
import os
import shutil
import subprocess
import sys
from datetime import datetime
from pathlib import Path

import yaml

HERE = Path(__file__).resolve().parent
SLO_MAIN = HERE.parent / "slo-aware" / "main.py"
TEMPLATES = HERE.parent / "slo-aware" / "config" / "templates"

# plot labels. a name missing here is used as written.
SIDELOADS = {
    "bc": "betweenness-centrality",
    "bfs": "BFS",
    "cc": "connected-components",
    "cc_sv": "Shiloach-Vishkin",
    "pr": "PageRank",
    "pr_spmv": "PageRank SpMV",
    "sssp": "SSSP",
    "tc": "triangle-count",
}


def main():
    parser = argparse.ArgumentParser(
        description="Run a matrix of SLO-aware experiments"
    )
    parser.add_argument("--config", type=Path, default=HERE / "config" / "default.yaml")
    args = parser.parse_args()

    spec = _spec(args.config)
    configs = _generate(spec, HERE / "tmp_configs")
    stamp = datetime.now().strftime("%Y-%m-%d-%Hh%M")
    results = HERE / "results" / stamp
    print(f"running {len(configs)} experiments into {results}")
    for path in configs:
        print(f"▶ {path.stem}")
        subprocess.run(
            [
                sys.executable,
                str(SLO_MAIN),
                "--config",
                str(path),
                "--results",
                str(results / path.stem),
            ],
            check=True,
        )


def _spec(path):
    data = yaml.safe_load(path.read_text()) or {}
    experiments = data.get("experiments") or {}
    cores = experiments.get("cores")
    slo_us = experiments.get("slo-us")
    if isinstance(cores, bool) or not isinstance(cores, int) or cores < 1:
        raise SystemExit("experiments.cores must be a positive integer")
    if isinstance(slo_us, bool) or not isinstance(slo_us, int):
        raise SystemExit("experiments.slo-us must be an integer")
    schedulers = _names(data.get("schedulers"), "schedulers")
    sideloads = _names(data.get("sideloads"), "sideloads")
    for name in sideloads:
        template = TEMPLATES / f"{name}.yaml"
        if not template.is_file():
            raise SystemExit(f"missing sideload template {template}")
    if not (TEMPLATES / "base.yaml").is_file():
        raise SystemExit(f"missing {TEMPLATES / 'base.yaml'}")
    return {
        "cores": cores,
        "slo-us": slo_us,
        "schedulers": schedulers,
        "sideloads": sideloads,
        "overrides": _overrides(data),
    }


# written into every generated run so they win over templates/base.yaml
OPTION_KEYS = ("memcached", "memtier_benchmark")


def _overrides(data):
    overrides = {}
    for key in OPTION_KEYS:
        value = data.get(key)
        if value is None:
            continue
        if not isinstance(value, dict):
            raise SystemExit(f"{key} must be a mapping of options")
        overrides[key] = value
    return overrides


def _names(value, key):
    if not isinstance(value, list) or not value:
        raise SystemExit(f"{key} must be a non-empty list")
    names = []
    for item in value:
        name = str(item).strip()
        if not name or "/" in name or name in (".", ".."):
            raise SystemExit(f"invalid {key} entry {item!r}")
        if name not in names:
            names.append(name)
    return names


def _generate(spec, dest):
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    cores = spec["cores"]
    slo_us = spec["slo-us"]
    paths = []
    for sched in spec["schedulers"]:
        for sideload in spec["sideloads"]:
            paths.append(
                _write(dest, sched, sideload, cores, slo_us, spec["overrides"])
            )
    return paths


def _write(dest, sched, sideload, cores, slo_us, overrides):
    label = SIDELOADS.get(sideload, sideload)
    if sched in ("linux", "linux-static"):
        title = "EEVDF scheduler"
    elif sched == "simple":
        title = "Simple scheduler"
    else:
        title = f"{sched} scheduler"
    experiment = {
        "name": f"{title} with {cores} cores ({label} sideload)",
        "sched": sched,
        "cores": cores,
        "slo-us": slo_us,
    }
    if sched == "linux-static":
        memcached = cores // 2
        gapbs = cores - memcached
        if memcached < 1 or gapbs < 1:
            raise SystemExit("linux-static needs at least 2 cores to split")
        experiment["name"] = (
            f"{title} with {cores} cores "
            f"({memcached} for memcached, {gapbs} for {label} sideload)"
        )
        experiment["memcached-cores"] = memcached
        experiment["gapbs-cores"] = gapbs
    document = {
        "extends": [
            _rel(dest, TEMPLATES / "base.yaml"),
            _rel(dest, TEMPLATES / f"{sideload}.yaml"),
        ],
        "experiment": experiment,
    }
    document.update(overrides)
    path = dest / f"{sched}_{cores}_{sideload}.yaml"
    path.write_text(yaml.safe_dump(document, sort_keys=False))
    return path


def _rel(dest, target):
    return Path(os.path.relpath(target, dest)).as_posix()


if __name__ == "__main__":
    main()
