"""How the runner launches scx_dyn-1."""

from pathlib import Path


def floor_cores(config, cores: int) -> int:
    """Cores memcached starts with. A level at p99 0, else `floor`, else a quarter."""
    if config.dyn1.minimum_cores:
        resting = [count for above, count in config.dyn1.minimum_cores if above <= 0]
        floor = max(resting) if resting else 1
    else:
        floor = config.dyn1.floor
        if floor is None:
            floor = cores // 4
    if floor < 1:
        floor = 1
    return min(floor, cores)


def batch_cooldown_ms(config) -> int:
    """batch-background-jobs.cooldown-ms. Missing means the 200 ms default."""
    ms = config.dyn1.batch_cooldown_ms
    if ms is None:
        ms = 200
    if ms < 0:
        ms = 0
    return ms


def extra_args(config, cores: int, out: Path) -> list[str]:
    args = [
        "-f",
        str(out / "slo-feedback"),
        "-c",
        str(cores),
    ]
    levels = config.dyn1.minimum_cores
    if levels:
        spec = ",".join(f"{above}:{count}" for above, count in levels)
        args.extend(["-M", spec])
    else:
        args.extend(["-F", str(floor_cores(config, cores))])
    args.extend(
        [
            "-P",
            "1" if config.dyn1.enabled_p99_sampling else "0",
            "-b",
            "1" if config.dyn1.batch_enabled else "0",
            "-B",
            str(batch_cooldown_ms(config)),
        ]
    )
    if config.dyn1.shed_cooldown_ms is not None:
        args.extend(["-C", str(config.dyn1.shed_cooldown_ms)])
    if config.dyn1.shed_stop_above_us is not None:
        args.extend(["-S", str(config.dyn1.shed_stop_above_us)])
    if config.dyn1.util_add_over_pct is not None:
        args.extend(["-A", str(config.dyn1.util_add_over_pct)])
    if config.dyn1.util_remove_below_pct is not None:
        args.extend(["-D", str(config.dyn1.util_remove_below_pct)])
    if config.dyn1.rise_every_us is not None:
        args.extend(["-R", str(config.dyn1.rise_every_us)])
    args.extend(["-s", str(out / "side-cores")])
    return args


def side_workers(config, cores: int) -> int:
    """One process per core the side load can receive at the starting floor."""
    return max(cores - floor_cores(config, cores), 1)


def side_path(out: Path) -> Path:
    return out / "side-cores"


def side_unit() -> str:
    return "processes"
