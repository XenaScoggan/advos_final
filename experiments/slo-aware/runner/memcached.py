import os
import re
import shlex
import subprocess
import time
from pathlib import Path

# memtier --realtime-latencies, one completed second. p99 is in milliseconds.
_INST_P99 = re.compile(
    r"latency \[inst\s*\] n=\S+\s+p50\s+[\d.]+\s+p95\s+[\d.]+\s+p99\s+([\d.]+)"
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


class Memtier:
    def run(
        self,
        out: Path,
        username: str,
        args: list[str],
        feedback: Path | None = None,
        slo_us: int = 0,
    ):
        remote = " ".join([MEMTIER_SCRIPT, *(shlex.quote(arg) for arg in args)])
        log = open(out / "memtier.txt", "w")
        seq = 0
        ssh = subprocess.Popen(
            ["ssh", "-n", "-i", str(SSH_KEY), f"{username}@10.0.2.2", remote],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        try:
            for line in ssh.stdout:
                log.write(line)
                log.flush()
                if feedback is None or slo_us <= 0:
                    continue
                match = _INST_P99.search(line)
                if match is None:
                    continue
                seq += 1
                _publish_p99(feedback, seq, round(float(match.group(1)) * 1000), slo_us)
        finally:
            log.close()
            returncode = ssh.wait()
        if returncode != 0:
            raise SystemExit(f"memtier exited {returncode}, see {out / 'memtier.txt'}")
