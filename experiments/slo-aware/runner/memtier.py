import os
import re
import subprocess
import threading
import time
from pathlib import Path

from config.scenario import expand
from runner.cgroups import privileged

# memtier --realtime-latencies, one completed second. p99 is in milliseconds.
_INST_P99 = re.compile(
    r"\[RUN #\d+\s+[\d.]+%\s+(\d+)s\] latency \[inst\s*\] n=\S+"
    r"\s+p50\s+[\d.]+\s+p95\s+[\d.]+\s+p99\s+([\d.]+)"
)
_CLOCK = re.compile(r"(\[RUN #\d+\s+[\d.]+%\s+)(\d+)(s\])")
_REPLACED = (
    "test-time",
    "rate-limiting",
    "threads",
    "clients",
    "clients-start",
    "clients-step",
    "step-duration",
)

MEMTIER = Path.home() / "code" / "memtier_benchmark" / "memtier_benchmark"


def _publish_p99(path: Path, seq: int, p99_us: int, slo_us: int):
    temporary = path.with_suffix(".tmp")
    temporary.write_text(f"{seq} {p99_us} {slo_us}\n")
    os.replace(temporary, path)


def _without(args, names):
    prefixes = tuple(f"--{name}=" for name in names)
    flags = {f"--{name}" for name in names}
    kept = []
    skip = False
    for arg in args:
        if skip:
            skip = False
            continue
        if arg in flags:
            skip = True
            continue
        if arg.startswith(prefixes):
            continue
        kept.append(arg)
    return kept


def _int_option(args, name):
    prefix = f"--{name}="
    for arg in reversed(args):
        if arg.startswith(prefix):
            return int(arg.split("=", 1)[1])
    raise SystemExit(f"memtier_benchmark.{name} is required")


def _stamp(line, second):
    """Replace memtier's test-clock second with seconds since the scenario started."""
    return _CLOCK.sub(
        lambda match: f"{match.group(1)}{second}{match.group(3)}",
        line,
        count=1,
    )


class _Tails:
    """Worst p99 across the memtiers running in one step, published once per second."""

    def __init__(self, processes, publish):
        self.processes = processes
        self.publish = publish
        self.samples = {}
        self.published = set()
        self.newest = -1
        self._lock = threading.Lock()

    def add(self, proc, line):
        match = _INST_P99.search(line)
        if match is None:
            return
        second = int(match.group(1))
        p99 = float(match.group(2))
        with self._lock:
            self.samples.setdefault(second, {})[proc] = p99
            self.newest = max(self.newest, second)
            ready = [
                stamp
                for stamp, values in self.samples.items()
                if stamp not in self.published
                and (len(values) == self.processes or stamp < self.newest)
            ]
            for stamp in sorted(ready):
                self._emit(stamp)

    def flush(self):
        with self._lock:
            for stamp in sorted(self.samples):
                if stamp not in self.published:
                    self._emit(stamp)

    def _emit(self, stamp):
        self.published.add(stamp)
        self.publish(max(self.samples[stamp].values()))


class Memtier:
    def run(
        self,
        out: Path,
        args: list[str],
        scenario: dict,
        cpus: str,
        cgroup: Path,
        feedback: Path | None = None,
        slo_us: int = 0,
    ):
        if not MEMTIER.is_file():
            raise SystemExit(f"missing {MEMTIER}")
        steps = expand(scenario, _int_option(args, "threads"), _int_option(args, "clients"))
        log = open(out / "memtier.txt", "w")
        seq = 0
        origin = time.monotonic()

        def publish(p99_ms):
            nonlocal seq
            if feedback is None or slo_us <= 0:
                return
            seq += 1
            _publish_p99(feedback, seq, round(p99_ms * 1000), slo_us)

        try:
            for number, step in enumerate(steps, start=1):
                if "clients_start" in step:
                    label = (
                        f"{step['requested_start']}->{step['requested']} req/s "
                        f"(offered {step['offered_start']}->{step['offered_end']})"
                    )
                    if step.get("hold_seconds"):
                        label += f", hold {step['hold_seconds']}s"
                else:
                    label = f"{step['requested']} req/s"
                print(
                    f"memtier step {number}/{len(steps)}: {label} "
                    f"for {step['seconds']}s ({step['processes']} processes)"
                )
                hold = f" hold_seconds={step['hold_seconds']}" if step.get("hold_seconds") else ""
                log.write(
                    f"# step seconds={step['seconds']} processes={step['processes']} "
                    f"threads={step['threads']} clients={step['clients']} "
                    f"rate-limiting={step['rate_limiting']} requested={step['requested']}"
                    f"{hold}\n"
                )
                log.flush()
                if step["processes"] == 0:
                    time.sleep(step["seconds"])
                else:
                    self._step(out, log, args, step, origin, publish, cpus, cgroup)
        finally:
            log.close()

    def _step(self, out, log, args, step, origin, publish, cpus, cgroup):
        command = _without(args, _REPLACED) + [
            f"--threads={step['threads']}",
            f"--clients={step['clients']}",
            f"--test-time={step['seconds']}",
            f"--rate-limiting={step['rate_limiting']}",
        ]
        if "clients_start" in step:
            command += [
                f"--clients-start={step['clients_start']}",
                f"--clients-step={step['clients_step']}",
                f"--step-duration={step['step_duration']}",
            ]
        # The shell enters the memtier cpuset, then execs. taskset keeps the
        # client on those CPUs; the cpuset keeps everyone else off them.
        launch = privileged(
            ["taskset", "-c", cpus, "stdbuf", "-oL", str(MEMTIER), *command],
            cgroup,
        )
        procs = []
        buffers = [[] for _ in range(step["processes"])]
        tails = _Tails(step["processes"], publish)
        try:
            for _ in range(step["processes"]):
                procs.append(
                    subprocess.Popen(
                        launch,
                        stdin=subprocess.DEVNULL,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT,
                        text=True,
                        bufsize=1,
                    )
                )
            readers = [
                threading.Thread(
                    target=_read, args=(proc, buffers[index], index, tails, origin)
                )
                for index, proc in enumerate(procs)
            ]
            for reader in readers:
                reader.start()
            for reader in readers:
                reader.join()
            codes = [proc.wait() for proc in procs]
        finally:
            for proc in procs:
                if proc.poll() is None:
                    proc.kill()
        tails.flush()
        for index, buffer in enumerate(buffers):
            log.write(f"# process {index}\n")
            log.writelines(buffer)
            if buffer and not buffer[-1].endswith("\n"):
                log.write("\n")
            log.flush()
        failed = [code for code in codes if code != 0]
        if failed:
            raise SystemExit(f"memtier exited {failed[0]}, see {out / 'memtier.txt'}")
        if not any("ALL STATS" in "".join(buffer) for buffer in buffers):
            raise SystemExit(f"memtier produced no ALL STATS table, see {out / 'memtier.txt'}")


def _read(proc, buffer, index, tails, origin):
    for line in proc.stdout:
        stamped = _stamp(line, max(0, int(time.monotonic() - origin)))
        buffer.append(stamped)
        tails.add(index, stamped)
