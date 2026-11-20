"""How the runner launches scx_dyn-1."""

from pathlib import Path


def floor_cores(config, cores: int) -> int:
    """Minimum memcached cores. A missing config means a quarter. At least 1."""
    floor = config.floor
    if floor is None:
        floor = cores // 4
    if floor < 1:
        floor = 1
    return min(floor, cores)


def extra_args(config, cores: int, out: Path) -> list[str]:
    floor = floor_cores(config, cores)
    return [
        "-f",
        str(out / "slo-feedback"),
        "-c",
        str(cores),
        "-F",
        str(floor),
        "-s",
        str(out / "side-cores"),
    ]


def side_workers(config, cores: int) -> int:
    """One process per core the side load can receive at the starting floor."""
    return max(cores - floor_cores(config, cores), 1)


def side_path(out: Path) -> Path:
    return out / "side-cores"


def side_unit() -> str:
    return "processes"
