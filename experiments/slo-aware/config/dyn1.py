"""experiment.config for the dyn-1 scheduler."""


class Dyn1:
    def __init__(self, raw):
        raw = raw or {}
        floor = raw.get("floor")
        self.floor = None if floor is None else int(floor)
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
        rise = raw.get("rise") or {}
        if not isinstance(rise, dict):
            rise = {}
        every = rise.get("add-core-every-x-ms")
        self.rise_every_us = None if every is None else int(every)
