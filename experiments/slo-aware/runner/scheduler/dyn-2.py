"""How the runner launches scx_dyn-2.

With borrowing on (the default), idle memcached cores run side-load work, so the runner must not stop
spare side processes: there is one process per core of the test set, and the loader gets no -s, so the
side-cores file is never written and every process keeps running. With borrowing off, dyn-2 partitions
cores like dyn-1 and the runner stops the processes that have no core, exactly as for dyn-1.
"""

from pathlib import Path


def floor_cores(config, cores: int) -> int:
    """Fewest memcached cores: `floor`, else a quarter of the test set, at least one."""
    floor = config.dyn2.floor
    if floor is None:
        floor = cores // 4
    return min(max(floor, 1), cores)


def extra_args(config, cores: int, out: Path) -> list[str]:
    d = config.dyn2
    args = [
        "-f",
        str(out / "slo-feedback"),
        "-c",
        str(cores),
        "-F",
        str(floor_cores(config, cores)),
        "-w",
        "1" if d.borrow_enabled else "0",
        "-b",
        "1" if d.batch_enabled else "0",
    ]
    optional = [
        ("-W", d.borrow_slice_us),
        ("-B", d.batch_cooldown_ms),
        ("-P", d.period_us),
        ("-D", d.delay_high_us),
        ("-d", d.delay_low_us),
        ("-U", d.util_high_pct),
        ("-u", d.util_low_pct),
        ("-K", d.calm_ms),
    ]
    for flag, value in optional:
        if value is not None:
            args.extend([flag, str(max(int(value), 0))])
    if not d.borrow_enabled:
        args.extend(["-s", str(side_path(out))])
    return args


def side_workers(config, cores: int) -> int:
    """Borrowing: one process per core, all always running. Otherwise one per core at the floor."""
    if config.dyn2.borrow_enabled:
        return max(cores, 1)
    return max(cores - floor_cores(config, cores), 1)


def side_path(out: Path) -> Path:
    # Always given to the side-load runner: it selects one single-threaded process per core slot.
    # The loader writes it only without borrowing (-s above); a file that never appears stops nobody.
    return out / "side-cores"


def side_unit() -> str:
    return "processes"
