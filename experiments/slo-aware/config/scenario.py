import json
import math
from pathlib import Path

# One 4-thread memtier on the host sustained about 55k requests/s.
# A higher target is split across processes, each with its own --rate-limiting.
MAX_OPS_PER_PROCESS = 60_000

SCENARIOS = Path(__file__).resolve().parent / "scenarios"


def load(name):
    """Read config/scenarios/<name>.json. Rates are aggregate requests/sec."""
    if (
        not isinstance(name, str)
        or not name.strip()
        or "/" in name
        or name.strip() in (".", "..")
    ):
        raise SystemExit(f"invalid scenario name {name!r}")
    path = SCENARIOS / f"{name.strip()}.json"
    if not path.is_file():
        raise SystemExit(f"missing scenario {path}")
    data = json.loads(path.read_text())
    segments = data.get("memtier_rate")
    if not isinstance(segments, list) or not segments:
        raise SystemExit(f"{path.name} memtier_rate must be a non-empty list")
    cleaned = []
    for index, segment in enumerate(segments, start=1):
        if not isinstance(segment, dict):
            raise SystemExit(f"{path.name} segment {index} must be a mapping")
        duration = segment.get("duration_ms")
        if isinstance(duration, bool) or not isinstance(duration, int):
            raise SystemExit(f"{path.name} segment {index} duration_ms must be an integer")
        if duration < 1000 or duration % 1000:
            raise SystemExit(
                f"{path.name} segment {index} duration_ms must be a positive multiple of 1000"
            )
        cleaned.append(
            {
                "start_rate": _rate(segment.get("start_rate"), path.name, index, "start_rate"),
                "end_rate": _rate(segment.get("end_rate"), path.name, index, "end_rate"),
                "duration_ms": duration,
            }
        )
    max_ops = data.get("max_ops_per_memtier", MAX_OPS_PER_PROCESS)
    if isinstance(max_ops, bool) or not isinstance(max_ops, int) or max_ops < 1:
        raise SystemExit(f"{path.name} max_ops_per_memtier must be a positive integer")
    return {
        "name": str(data.get("name") or name.strip()),
        "memtier_rate": cleaned,
        "max_ops_per_memtier": max_ops,
    }


def expand(scenario, threads, clients):
    """One memtier invocation per segment.

    A constant rate is one fixed --rate-limiting. A rising rate is also one
    invocation: memtier cannot change --rate-limiting mid-run, but it can add
    clients on a staircase, and each new client carries the same per-connection
    cap, so the aggregate rate climbs the line. A rise adds one connection per
    second, the finest step memtier can make. The opening client count and the
    per-connection cap are chosen together so the first second is near the
    start rate and the last second reaches the end rate. A constant segment at
    that end rate stays in the same invocation. The clients finish climbing
    when the rise ends, and the remaining test time holds that client count,
    so memtier does not exit and drain between the slope and the hold. A
    falling rate is a few fixed holds along the line, because memtier cannot
    remove clients. A rate of zero offers no load.
    """
    if threads < 1 or clients < 1:
        raise SystemExit("memtier threads and clients must be positive")
    max_ops = scenario["max_ops_per_memtier"]
    segments = scenario["memtier_rate"]
    steps = []
    index = 0
    while index < len(segments):
        segment = segments[index]
        seconds = segment["duration_ms"] // 1000
        start = round(segment["start_rate"])
        end = round(segment["end_rate"])
        index += 1
        if start <= 0 and end <= 0:
            _hold(steps, _idle(seconds))
            continue
        if start == end or seconds < 2:
            _hold(steps, _fixed(max(start, end), seconds, threads, clients, max_ops))
            continue
        if end < start:
            for step in _falling(start, end, seconds, threads, clients, max_ops):
                _hold(steps, step)
            continue
        hold = 0
        while index < len(segments) and _same_rate(segments[index], end):
            hold += segments[index]["duration_ms"] // 1000
            index += 1
        _hold(steps, _rising(start, end, seconds, threads, clients, max_ops, hold))
    return steps


def _same_rate(segment, rate):
    """True when a segment is a flat rate equal to `rate`."""
    start = round(segment["start_rate"])
    end = round(segment["end_rate"])
    return start == end == rate


def _hold(steps, step):
    """Join a fixed step onto the previous one when the launch is identical."""
    if (
        steps
        and "clients_start" not in steps[-1]
        and "clients_start" not in step
        and {key: steps[-1][key] for key in ("processes", "threads", "clients", "rate_limiting")}
        == {key: step[key] for key in ("processes", "threads", "clients", "rate_limiting")}
    ):
        steps[-1]["seconds"] += step["seconds"]
        steps[-1]["requested"] = max(steps[-1]["requested"], step["requested"])
        return
    steps.append(step)


def _idle(seconds):
    return {
        "seconds": seconds,
        "requested": 0,
        "processes": 0,
        "threads": 0,
        "clients": 0,
        "rate_limiting": 0,
    }


def _fixed(rate, seconds, threads, clients, max_ops):
    processes, step_threads, step_clients, limit = layout(rate, threads, clients, max_ops)
    return {
        "seconds": seconds,
        "requested": rate,
        "processes": processes,
        "threads": step_threads,
        "clients": step_clients,
        "rate_limiting": limit,
    }


def _falling(start, end, seconds, threads, clients, max_ops):
    """Fixed-rate holds along a downward line. Two seconds each, the last one shorter."""
    width = 2 if seconds >= 4 else 1
    pieces = []
    done = 0
    while done < seconds:
        span = min(width, seconds - done)
        if done + span >= seconds:
            rate = end
        else:
            mid = done + span / 2
            rate = round(start + (end - start) * mid / seconds)
        pieces.append(_fixed(max(rate, 1), span, threads, clients, max_ops))
        done += span
    return pieces


def _rising(start, end, seconds, threads, _clients, max_ops, hold_seconds=0):
    """Client staircase whose aggregate rate follows start -> end.

    One new connection per second. That is memtier's smallest staircase step.
    Offered load scales with the client count, so the opening count is the one
    that puts the first second nearest `start`, and the per-connection cap is
    what makes the last second reach `end`. `hold_seconds` is extra test time
    at the final client count, in the same processes.
    """
    processes = max(1, math.ceil(end / max_ops))
    end_each = math.ceil(end / processes)
    additions = max(1, seconds - 1)
    clients_start, clients_end, limit = _staircase(start, end_each, additions, processes, threads)
    built = {
        "seconds": seconds + hold_seconds,
        "requested": end,
        "requested_start": start,
        "offered_start": processes * threads * clients_start * limit,
        "offered_end": processes * threads * clients_end * limit,
        "processes": processes,
        "threads": threads,
        "clients": clients_end,
        "clients_start": clients_start,
        "clients_step": 1,
        "step_duration": 1,
        "rate_limiting": limit,
    }
    if hold_seconds:
        built["hold_seconds"] = hold_seconds
    return built


def _staircase(start, end_each, additions, processes, threads):
    """Opening clients, final clients, and the shared per-connection cap.

    Each second adds one client. The cap is a ceiling, so the last second is
    at least the end rate. Among those staircases, pick the opening count
    whose first second is closest to `start`.
    """
    best = None
    clients_start = 1
    while True:
        clients_end = clients_start + additions
        limit = max(1, math.ceil(end_each / (threads * clients_end)))
        offered_start = processes * threads * clients_start * limit
        offered_end = processes * threads * clients_end * limit
        rank = (abs(offered_start - start), abs(offered_end - end_each * processes), clients_start)
        if best is None or rank < best[0]:
            best = (rank, clients_start, clients_end, limit)
        # A cap of one request per connection only climbs from here.
        if limit == 1 and offered_start >= start and offered_end >= end_each * processes:
            break
        if start <= 0:
            break
        clients_start += 1
    return best[1], best[2], best[3]


def layout(rate, threads, clients, max_ops):
    """Return (processes, threads, clients, per-connection rate limit).

    The limit is a ceiling, so the offered rate is at least `rate`. Below one
    request per configured connection, the fan-out shrinks to one connection
    per request. Above `max_ops`, the rate is spread across more processes.
    """
    if rate <= 0:
        return (0, 0, 0, 0)
    processes = max(1, math.ceil(rate / max_ops))
    share = math.ceil(rate / processes)
    fanout = threads * clients
    if share >= fanout:
        return (processes, threads, clients, math.ceil(share / fanout))
    return (processes, 1, share, 1)


def _rate(value, filename, index, key):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise SystemExit(f"{filename} segment {index} {key} must be a number")
    if value < 0:
        raise SystemExit(f"{filename} segment {index} {key} must be >= 0")
    return float(value)
