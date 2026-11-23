import os
import shlex
from pathlib import Path

import yaml
from config.scenario import load as load_scenario

ROOT = Path(__file__).resolve().parents[3]


def load(path):
    path = Path(path)
    data = _read(path)
    experiment = data["experiment"]
    scenario = load_scenario(experiment.get("scenario"))
    data["scenario"] = scenario
    config = Config(
        data["memtier_benchmark"],
        experiment,
        data["memcached"],
        data["perf-memcached"],
        data["perf-sideload"],
        data.get("gapbs") or {},
        data.get("stress-ng") or {},
        scenario,
    )
    config.name = path.stem
    config.document = data
    return config


# SEPARTE CONFIG FOR DYN-1


class Config:
    def __init__(
        self,
        memtier: dict,
        experiment: dict,
        memcached: dict,
        perf_memcached: dict,
        perf_sideload: dict,
        gapbs: dict,
        stress: dict,
        scenario: dict,
    ):
        self.cores = experiment["cores"]
        self.sched = experiment["sched"]
        self.label = str(experiment.get("name") or "")
        self.memcached_cores = experiment.get("memcached-cores")
        self.gapbs_cores = experiment.get("gapbs-cores")
        self.stress_cores = experiment.get("stress-ng-cores")
        if "slo-us" not in experiment:
            raise SystemExit("experiment.slo-us is required")
        self.slo_us = int(experiment["slo-us"])
        raw_floor = (experiment.get("config") or {}).get("floor")
        self.floor = None if raw_floor is None else int(raw_floor)
        self.scenario = scenario
        self.memtier_args = option_args(memtier, "memtier_benchmark")
        if not self.memtier_args:
            raise SystemExit("memtier_benchmark config has no options")
        self.memcached_args = option_args(memcached, "memcached")
        if not self.memcached_args:
            raise SystemExit("memcached config has no options")
        self.perf_memcached_args = option_args(perf_memcached, "perf-memcached")
        self.perf_sideload_args = option_args(perf_sideload, "perf-sideload")
        self.gapbs_enabled = bool(gapbs.get("enabled", False))
        self.gapbs_workload = str(gapbs.get("workload", ""))
        self.gapbs_options = shlex.split(str(gapbs.get("options") or ""))
        if self.gapbs_enabled and (
            not self.gapbs_workload or "/" in self.gapbs_workload
        ):
            raise SystemExit("gapbs.workload is required when gapbs is enabled")
        self.stress_enabled = bool(stress.get("enabled", False))
        self.stress_workload = str(stress.get("workload", ""))
        if self.stress_enabled and self.stress_workload not in ("matrixprod", "prime"):
            raise SystemExit("stress-ng.workload must be matrixprod or prime")
        if self.gapbs_enabled and self.stress_enabled:
            raise SystemExit("enable gapbs or stress-ng, not both")
        self.cloudlab_username = cloudlab_username()
        self.name = ""
        self.document = {}

    def dump(self, path):
        path.write_text(yaml.safe_dump(self.document, sort_keys=False))


def _read(path):
    data = yaml.safe_load(path.read_text()) or {}
    parents = data.pop("extends", None) or []
    if isinstance(parents, str):
        parents = [parents]
    merged = {}
    for parent in parents:
        merged = _merge(merged, _read(path.parent / parent))
    return _merge(merged, data)


def _merge(base, override):
    merged = dict(base)
    for key, value in override.items():
        if isinstance(value, dict) and isinstance(merged.get(key), dict):
            merged[key] = _merge(merged[key], value)
        else:
            merged[key] = value
    return merged


def cloudlab_username():
    name = os.environ.get("CLOUDLAB_USERNAME", "").strip()
    if name:
        return name
    env_path = ROOT / ".env"
    if env_path.is_file():
        for raw in env_path.read_text().splitlines():
            line = raw.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            if key.strip() != "CLOUDLAB_USERNAME":
                continue
            name = value.strip().strip("\"'")
            if name:
                return name
    raise SystemExit("set CLOUDLAB_USERNAME in .env to the CloudLab host account")


def option_args(options, name):
    """Turn a mapping of program options into --key=value argv."""
    if not isinstance(options, dict):
        raise SystemExit(f"{name} config must be a mapping of options")
    args = []
    for key, value in options.items():
        flag = str(key).strip().lstrip("-")
        if not flag:
            raise SystemExit(f"empty {name} option name: {key!r}")
        args.extend(_flag(flag, value))
    return args


def _flag(flag, value):
    if value is None or value is False:
        return []
    if value is True:
        return [f"--{flag}"]
    if isinstance(value, list):
        built = []
        for item in value:
            built.extend(_flag(flag, item))
        return built
    return [f"--{flag}={value}"]
