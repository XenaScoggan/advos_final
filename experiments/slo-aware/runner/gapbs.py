import subprocess
from pathlib import Path

GAPBS = Path.home() / "code" / "gapbs"


class Gapbs:
    def __init__(self):
        self.proc = None
        self._log = None

    def start(self, out: Path, test_cpus: str, workload: str, options: list[str]):
        binary = GAPBS / workload
        if not binary.is_file():
            raise SystemExit(f"missing {binary}")
        self._log = open(out / "gapbs.txt", "w")
        self.proc = subprocess.Popen(
            ["sudo", "taskset", "-c", test_cpus, str(binary), *options],
            stdout=self._log,
            stderr=subprocess.STDOUT,
        )

    def stop(self):
        proc = self.proc
        self.proc = None
        if proc is not None and proc.poll() is None:
            subprocess.run(["sudo", "kill", "-INT", str(proc.pid)], check=False)
            proc.wait()
        if self._log is not None:
            self._log.close()
            self._log = None
