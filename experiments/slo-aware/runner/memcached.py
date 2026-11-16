import os
import re
import shlex
import subprocess
import threading
import time
from pathlib import Path

from config.scenario import expand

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

MEMTIER_SCRIPT = "~/code/advos_final/experiments/slo-aware/runner/run_memtier.sh"
SSH_KEY = Path.home() / ".ssh" / "vm_to_host"


def _port(args):
    for arg in args:
        if arg.startswith("--port="):
            return int(arg.split("=", 1)[1])
    return 11211


def listening(port):
    output = subprocess.run(
        ["ss", "-ltn"], capture_output=True, text=True, check=False
    ).stdout
    return f":{port} " in output


def wait_until(predicate, attempts=50):
    for _ in range(attempts):
        if predicate():
            return True
        time.sleep(0.1)
    return False


class Memcached:
    def __init__(self):
        self.proc = None
        self._log = None

    def start(self, out: Path, test_cpus: str, args: list[str]):
        port = _port(args)
        subprocess.run(
            ["sudo", "systemctl", "stop", "memcached"],
            check=False,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        subprocess.run(
            ["sudo", "pkill", "-x", "memcached"],
            check=False,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if not wait_until(lambda: not listening(port)):
            raise SystemExit(f"port {port} stayed busy after stopping memcached")
        self._log = open(out / "memcached.txt", "w")
        self.proc = subprocess.Popen(
            ["sudo", "taskset", "-c", test_cpus, "memcached", *args],
            stdout=self._log,
            stderr=subprocess.STDOUT,
        )
        if not wait_until(lambda: listening(port)):
            raise SystemExit(f"memcached did not start listening on port {port}")

    def stop(self):
        subprocess.run(
            ["sudo", "pkill", "-x", "memcached"],
            check=False,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        self.proc = None
        if self._log is not None:
            self._log.close()
            self._log = None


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
        username: str,
        args: list[str],
        scenario: dict,
        feedback: Path | None = None,
        slo_us: int = 0,
    ):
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
                else:
                    label = f"{step['requested']} req/s"
                print(
                    f"memtier step {number}/{len(steps)}: {label} "
                    f"for {step['seconds']}s ({step['processes']} processes)"
                )
                log.write(
                    f"# step seconds={step['seconds']} processes={step['processes']} "
                    f"threads={step['threads']} clients={step['clients']} "
                    f"rate-limiting={step['rate_limiting']} requested={step['requested']}\n"
                )
                log.flush()
                if step["processes"] == 0:
                    time.sleep(step["seconds"])
                else:
                    self._step(out, log, username, args, step, origin, publish)
        finally:
            log.close()

    def _step(self, out, log, username, args, step, origin, publish):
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
        remote = " ".join([MEMTIER_SCRIPT, *(shlex.quote(arg) for arg in command)])
        procs = []
        buffers = [[] for _ in range(step["processes"])]
        tails = _Tails(step["processes"], publish)
        try:
            for _ in range(step["processes"]):
                procs.append(
                    subprocess.Popen(
                        ["ssh", "-n", "-i", str(SSH_KEY), f"{username}@10.0.2.2", remote],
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
