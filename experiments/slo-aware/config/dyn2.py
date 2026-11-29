"""experiment.config for the dyn-2 scheduler.

dyn-2's own keys live under `experiment.config.dyn-2`, so they never mix with dyn-1's keys that
templates/base.yaml sets at the top of `experiment.config`. The one mechanism both schedulers share,
batching pinned background jobs on side cores, is read from the same top-level
`batch-background-jobs` key as dyn-1, so both run with the same batching unless a run says otherwise.

    experiment:
      config:
        batch-background-jobs: {enabled: true, cooldown-ms: 2000}   # shared with dyn-1
        dyn-2:
          floor: 2                     # fewest memcached cores (default: a quarter of the test set)
          borrowing:
            enabled: true              # lend idle memcached cores to the side load
            slice-us: 200              # longest a borrower keeps a memcached core
          controller:
            period-us: 1000            # how often the kernel decides
            delay-high-us: 50          # queueing that adds cores
            delay-low-us: 10           # queueing below which cores may be given back
            util-high-pct: 80          # memcached core utilisation that adds a core
            util-low-pct: 40           # utilisation below which cores may be given back
            calm-ms: 50                # calm time before one core is given back

Every key is optional; a missing one keeps the scheduler's default.
"""


def _int(raw, key):
    value = raw.get(key)
    return None if value is None else int(value)


def _section(raw, key):
    value = raw.get(key) if isinstance(raw, dict) else None
    return value if isinstance(value, dict) else {}


class Dyn2:
    def __init__(self, raw):
        raw = raw if isinstance(raw, dict) else {}
        own = _section(raw, "dyn-2")
        self.floor = _int(own, "floor")

        borrowing = _section(own, "borrowing")
        self.borrow_enabled = bool(borrowing.get("enabled", True))
        self.borrow_slice_us = _int(borrowing, "slice-us")

        controller = _section(own, "controller")
        self.period_us = _int(controller, "period-us")
        self.delay_high_us = _int(controller, "delay-high-us")
        self.delay_low_us = _int(controller, "delay-low-us")
        self.util_high_pct = _int(controller, "util-high-pct")
        self.util_low_pct = _int(controller, "util-low-pct")
        self.calm_ms = _int(controller, "calm-ms")

        batch = _section(raw, "batch-background-jobs")
        self.batch_enabled = bool(batch.get("enabled", True))
        self.batch_cooldown_ms = _int(batch, "cooldown-ms")
