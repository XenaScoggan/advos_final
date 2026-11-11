import os
import subprocess
from pathlib import Path


def memcached_pid():
    found = subprocess.run(
        ["pgrep", "-n", "-x", "memcached"], capture_output=True, text=True, check=True
    )
    return int(found.stdout.strip())


class Perf:
    def __init__(self):
        self._procs = []

    def start(self, out: Path, mon_cpus: str, args: list[str], pid: int, name: str):
        env = os.environ.copy()
        env["LC_NUMERIC"] = "C"
        proc = subprocess.Popen(
            [
                "sudo",
                "taskset",
                "-c",
                mon_cpus,
                "perf",
                "stat",
                "-p",
                str(pid),
                "-o",
                str(out / f"perf-stat-{name}.txt"),
                *args,
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=env,
        )
        self._procs.append(proc)

    def stop(self):
        procs = self._procs
        self._procs = []
        for proc in procs:
            if proc.poll() is None:
                subprocess.run(["sudo", "kill", "-INT", str(proc.pid)], check=False)
        for proc in procs:
            proc.wait()
