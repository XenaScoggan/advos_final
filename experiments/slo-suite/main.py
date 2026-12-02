#!/usr/bin/env python3

import argparse
import os
import shutil
import subprocess
import sys
from datetime import datetime
from pathlib import Path

import yaml
from gridsearch import expand, suffix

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
    "prime": "prime",
    "matrixprod": "matrix product",
}


def main():
    parser = argparse.ArgumentParser(
        description="Run a matrix of SLO-aware experiments"
    )
    parser.add_argument("--config", type=Path, default=HERE / "config" / "default.yaml")
    args = parser.parse_args()

    data = yaml.safe_load(args.config.read_text()) or {}
    if data.get("jobs") is not None:
        configs = _jobs(args.config, data["jobs"])
    else:
        configs = _generate(_spec(args.config), HERE / "tmp_configs")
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


def _jobs(suite_config, jobs):
    """Run yaml files as written. Relative paths start at the slo-suite directory."""
    if not isinstance(jobs, list) or not jobs:
        raise SystemExit("jobs must be a non-empty list of yaml paths")
    paths = []
    seen = set()
    for item in jobs:
        raw = Path(str(item).strip())
        path = raw if raw.is_absolute() else (HERE / raw).resolve()
        if not path.is_file():
            path = (suite_config.parent / raw).resolve()
        if path.suffix not in (".yaml", ".yml") or not path.is_file():
            raise SystemExit(f"missing job config {raw}")
        if path in seen:
            continue
        seen.add(path)
        paths.append(path)
    stems = [path.stem for path in paths]
    if len(stems) != len(set(stems)):
        raise SystemExit("job configs must have distinct file names")
    return paths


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
    scenario = _scenario(experiments.get("scenario"))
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
        "scenario": scenario,
        "overrides": _overrides(data),
        "grid": data.get("gridsearch"),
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
    grid = spec["grid"]
    combos = expand(grid) if grid is not None else [None]
    paths = []
    for sched in spec["schedulers"]:
        for sideload in spec["sideloads"]:
            for combo in combos:
                paths.append(
                    _write(
                        dest,
                        sched,
                        sideload,
                        cores,
                        slo_us,
                        spec["scenario"],
                        spec["overrides"],
                        combo,
                        "" if grid is None else suffix(grid, combo),
                    )
                )
    return paths


def _write(dest, sched, sideload, cores, slo_us, scenario, overrides, grid, stem):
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
    if scenario is not None:
        experiment["scenario"] = scenario
    if sched == "linux-static":
        memcached = cores // 2
        side = cores - memcached
        if memcached < 1 or side < 1:
            raise SystemExit("linux-static needs at least 2 cores to split")
        experiment["name"] = (
            f"{title} with {cores} cores "
            f"({memcached} for memcached, {side} for {label} sideload)"
        )
        experiment["memcached-cores"] = memcached
        side_key = "stress-ng-cores" if _stress(sideload) else "gapbs-cores"
        experiment[side_key] = side
    if grid:
        experiment.update(grid)
        if stem:
            experiment["name"] = f"{experiment['name']} {stem.replace('_', ' ')}"
    document = {
        "extends": [
            _rel(dest, TEMPLATES / "base.yaml"),
            _rel(dest, TEMPLATES / f"{sideload}.yaml"),
        ],
        "experiment": experiment,
    }
    document.update(overrides)
    name = f"{sched}_{cores}_{sideload}"
    if stem:
        name = f"{name}_{stem}"
    path = dest / f"{name}.yaml"
    path.write_text(yaml.safe_dump(document, sort_keys=False))
    return path


def _scenario(value):
    """Suite scenario name. None keeps the one in templates/base.yaml."""
    if value is None:
        return None
    name = str(value).strip()
    if not name or "/" in name or name in (".", ".."):
        raise SystemExit(f"invalid experiments.scenario {value!r}")
    path = TEMPLATES.parent / "scenarios" / f"{name}.json"
    if not path.is_file():
        raise SystemExit(f"missing scenario {path}")
    return name


def _stress(sideload):
    """True when the sideload template runs stress-ng instead of GAPBS."""
    data = yaml.safe_load((TEMPLATES / f"{sideload}.yaml").read_text()) or {}
    stress = data.get("stress-ng") or {}
    return bool(stress.get("enabled", False))


def _rel(dest, target):
    return Path(os.path.relpath(target, dest)).as_posix()


if __name__ == "__main__":
    main()
