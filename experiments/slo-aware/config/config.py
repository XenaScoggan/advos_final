import os
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[3]


def load(path):
    data = yaml.safe_load(Path(path).read_text())
    memtier = data["memtier_benchmark"]
    experiment = data["experiment"]
    return Config(memtier, experiment)


class Config:
    def __init__(self, memtier: dict, experiment: dict):
        self.memtier_args = memtier_args(memtier)
        self.cores = experiment["cores"]
        self.sched = experiment["sched"]
        self.port = int(memtier["port"])
        self.cloudlab_username = cloudlab_username()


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


def memtier_args(options):
    """Turn a mapping of memtier_benchmark options into argv."""
    if not isinstance(options, dict):
        raise SystemExit("memtier_benchmark config must be a mapping of options")
    args = []
    for key, value in options.items():
        flag = str(key).strip().lstrip("-")
        if not flag:
            raise SystemExit(f"empty memtier option name: {key!r}")
        args.extend(_flag(flag, value))
    if not args:
        raise SystemExit("memtier_benchmark config has no options")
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
