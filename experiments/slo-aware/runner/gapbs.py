import subprocess
import threading
from pathlib import Path

GAPBS = Path.home() / "code" / "gapbs"


class Gapbs:
    def __init__(self):
        self.proc = None
        self._log = None
        self._thread = None
        self._stop = False
        self._lock = threading.Lock()

    def start(self, out: Path, test_cpus: str, workload: str, options: list[str]):
        binary = GAPBS / workload
        if not binary.is_file():
            raise SystemExit(f"missing {binary}")
        self._stop = False
        self._log = open(out / "gapbs.txt", "w")
        self._thread = threading.Thread(
            target=self._loop,
            args=(test_cpus, binary, options),
            daemon=True,
        )
        self._thread.start()

    def _loop(self, test_cpus, binary, options):
        while not self._stop:
            proc = subprocess.Popen(
                ["sudo", "taskset", "-c", test_cpus, str(binary), *options],
                stdout=self._log,
                stderr=subprocess.STDOUT,
            )
            with self._lock:
                self.proc = proc
            if self._stop:
                self._kill(proc)
            proc.wait()

    def stop(self):
        self._stop = True
        with self._lock:
            proc = self.proc
        if proc is not None and proc.poll() is None:
            self._kill(proc)
        if self._thread is not None:
            self._thread.join()
            self._thread = None
        self.proc = None
        if self._log is not None:
            self._log.close()
            self._log = None

    def _kill(self, proc):
        subprocess.run(["sudo", "kill", "-INT", str(proc.pid)], check=False)
