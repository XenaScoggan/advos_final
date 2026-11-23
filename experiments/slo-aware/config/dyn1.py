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
