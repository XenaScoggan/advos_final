"""experiment.config for the dyn-1 scheduler."""


class Dyn1:
    def __init__(self, raw):
        raw = raw or {}
        self.enabled_p99_sampling = bool(raw.get("enabled-p99-sampling", True))
        floor = raw.get("floor")
        self.floor = None if floor is None else int(floor)
        # (p99 or util-over at or above, cores). A list replaces `floor` and the half-SLO step.
        self.minimum_cores = []
        levels = raw.get("minimum-cores") or []
        above_key = "p99-above-ms" if self.enabled_p99_sampling else "util-over"
        if isinstance(levels, list):
            for level in levels:
                if not isinstance(level, dict):
                    continue
                above = level.get(above_key)
                cores = level.get("cores")
                if above is None or cores is None:
                    continue
                self.minimum_cores.append((int(above), int(cores)))
        self.minimum_cores.sort()
        batch = raw.get("batch-background-jobs") or {}
        if not isinstance(batch, dict):
            batch = {}
        self.batch_enabled = bool(batch.get("enabled", True))
        cooldown = batch.get("cooldown-ms")
        self.batch_cooldown_ms = None if cooldown is None else int(cooldown)
        shed = raw.get("shedding") or {}
        if not isinstance(shed, dict):
            shed = {}
        shed_cooldown = shed.get("cooldown-ms")
        self.shed_cooldown_ms = None if shed_cooldown is None else int(shed_cooldown)
        stop = shed.get("stop-at-p99-above-ms")
        self.shed_stop_above_us = None if stop is None else int(stop)
        util = raw.get("utilization") or {}
        if not isinstance(util, dict):
            util = {}
        add_over = util.get("add-core-if-over")
        self.util_add_over_pct = None if add_over is None else int(add_over)
        remove_below = util.get("remove-core-if-below")
        self.util_remove_below_pct = None if remove_below is None else int(remove_below)
        rise = raw.get("rise") or {}
        if not isinstance(rise, dict):
            rise = {}
        every = rise.get("add-core-every-x-ms")
        self.rise_every_us = None if every is None else int(every)
