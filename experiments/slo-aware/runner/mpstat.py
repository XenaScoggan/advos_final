import os
import signal
import subprocess
from pathlib import Path


class Mpstat:
    def __init__(self):
        self.proc = None
        self._file = None

    def start(self, out: Path, cpus: str, mon_cpus: str, name: str = "mpstat.txt"):
        self._file = open(out / name, "w")
        env = os.environ.copy()
        env["LC_NUMERIC"] = "C"
        self.proc = subprocess.Popen(
            ["taskset", "-c", mon_cpus, "mpstat", "-P", cpus, "1"],
            stdout=self._file,
            stderr=subprocess.DEVNULL,
            env=env,
        )

    def stop(self):
        proc = self.proc
        self.proc = None
        if proc is not None and proc.poll() is None:
            proc.send_signal(signal.SIGTERM)
            proc.wait()
        if self._file is not None:
            self._file.close()
            self._file = None
