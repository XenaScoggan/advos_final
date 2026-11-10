import os
import subprocess
from pathlib import Path


class Perf:
    def __init__(self):
        self.proc = None

    def start(self, out: Path, mon_cpus: str):
        server = subprocess.run(
            ["pgrep", "-n", "-x", "memcached"], capture_output=True, text=True, check=True
        ).stdout.strip()

        env = os.environ.copy()
        env["LC_NUMERIC"] = "C"
        self.proc = subprocess.Popen(
            ["sudo", "taskset", "-c", mon_cpus, "perf", "stat", "-p", server,
             "-o", str(out / "perf-stat-memtier.txt"),
             "-e", "task-clock,context-switches,cpu-migrations,page-faults"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=env,
        )

    def stop(self):
        proc = self.proc
        self.proc = None
        if proc is not None and proc.poll() is None:
            subprocess.run(["sudo", "kill", "-INT", str(proc.pid)], check=False)
            proc.wait()
