import subprocess
import time
from pathlib import Path
from runner.cgroups import privileged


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

    def start(
        self,
        out: Path,
        test_cpus: str,
        args: list[str],
        cgroup: Path | None = None,
    ):
        port = _port(args)
        subprocess.run(
            ["sudo", "systemctl", "stop", "memcached"],
            check=False,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        subprocess.run(
            ["sudo", "pkill", "-x", "memcached"],
            check=False,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if not wait_until(lambda: not listening(port)):
            raise SystemExit(f"port {port} stayed busy after stopping memcached")
        self._log = open(out / "memcached.txt", "w")
        self.proc = subprocess.Popen(
            privileged(["taskset", "-c", test_cpus, "memcached", *args], cgroup),
            stdin=subprocess.DEVNULL,
            stdout=self._log,
            stderr=subprocess.STDOUT,
        )
        if not wait_until(lambda: listening(port)):
            raise SystemExit(f"memcached did not start listening on port {port}")

    def stop(self):
        subprocess.run(
            ["sudo", "pkill", "-x", "memcached"],
            check=False,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        self.proc = None
        if self._log is not None:
            self._log.close()
            self._log = None
