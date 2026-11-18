"""CPU-bound sideload. One stress-ng worker process per core slot."""

import subprocess
import threading
import time
from pathlib import Path

# Template names, and the stress-ng stressor each one runs.
STRESSORS = {
    "matrixprod": "matrix",
    "prime": "prime",
}


def _comm(pid):
    try:
        return Path(f"/proc/{pid}/comm").read_text().strip()
    except OSError:
        return ""


def _descendants(pid):
    found = subprocess.run(
        ["pgrep", "-P", str(pid)],
        capture_output=True,
        text=True,
        check=False,
    )
    tree = []
    for part in found.stdout.split():
        child = int(part)
        tree.extend(_descendants(child))
        tree.append(child)
    return tree


def _find_worker(root):
    """The forked stressor, not the stress-ng parent that only waits."""
    for pid in _descendants(root):
        if _comm(pid).startswith("stress-ng-"):
            return pid
    return None


class StressNg:
    def __init__(self):
        self._procs = []
        self._logs = []
        self._yaml_paths = []
        self._pids = []
        self._running = 0
        self._side = None
        self._out = None
        self._watch_stop = threading.Event()
        self._watcher = None

    def start(self, out: Path, test_cpus: str, workload: str, workers: int, side_cores):
        stressor = STRESSORS.get(workload)
        if stressor is None:
            names = ", ".join(STRESSORS)
            raise SystemExit(f"unknown stress-ng workload {workload!r} (use {names})")
        if isinstance(workers, bool) or not isinstance(workers, int) or workers < 1:
            raise SystemExit("stress-ng worker count must be a positive integer")
        self._out = out
        self._side = side_cores
        for index in range(workers):
            log_path = out / f"stress-ng-{index}.txt"
            yaml_path = out / f"stress-ng-{index}.yaml"
            log = open(log_path, "w")
            command = [
                "sudo",
                "taskset",
                "-c",
                test_cpus,
                "stress-ng",
                f"--{stressor}",
                "1",
                "--timeout",
                "0",
                "--metrics-brief",
                "--yaml",
                str(yaml_path),
            ]
            # Own process group when a worker will be stopped, same as GAPBS.
            if side_cores is not None:
                proc = subprocess.Popen(
                    command,
                    stdin=subprocess.DEVNULL,
                    stdout=log,
                    stderr=subprocess.STDOUT,
                    process_group=0,
                )
            else:
                proc = subprocess.Popen(
                    command,
                    stdin=subprocess.DEVNULL,
                    stdout=log,
                    stderr=subprocess.STDOUT,
                )
            self._procs.append(proc)
            self._logs.append(log)
            self._yaml_paths.append(yaml_path)
        self._pids = [self._await_worker(proc) for proc in self._procs]
        self._running = len(self._pids)
        if side_cores is not None:
            self._resize(self._published(len(self._pids)))
            self._watcher = threading.Thread(target=self._watch, daemon=True)
            self._watcher.start()

    def pids(self):
        if not self._pids:
            raise SystemExit("stress-ng is not running")
        return list(self._pids)

    def stop(self):
        self._watch_stop.set()
        watcher = self._watcher
        self._watcher = None
        if watcher is not None:
            watcher.join(timeout=2)
        procs = self._procs
        self._procs = []
        for pid in self._pids:
            subprocess.run(["sudo", "kill", "-CONT", str(pid)], check=False)
        for proc in procs:
            if proc.poll() is not None:
                continue
            for pid in _descendants(proc.pid):
                if _comm(pid) == "stress-ng":
                    subprocess.run(["sudo", "kill", "-INT", str(pid)], check=False)
        for proc in procs:
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                for pid in _descendants(proc.pid) + [proc.pid]:
                    subprocess.run(["sudo", "kill", "-KILL", str(pid)], check=False)
                proc.wait()
        for log in self._logs:
            log.close()
        self._logs = []
        self._pids = []
        self._merge()

    def _await_worker(self, proc):
        deadline = time.time() + 5
        while time.time() < deadline:
            if proc.poll() is not None:
                raise SystemExit(f"stress-ng exited {proc.returncode}")
            found = _find_worker(proc.pid)
            if found is not None:
                return found
            time.sleep(0.05)
        raise SystemExit("stress-ng did not fork a worker")

    def _published(self, default):
        if self._side is None or not self._side.is_file():
            return default
        try:
            return int(self._side.read_text().strip())
        except ValueError:
            return default

    def _resize(self, want):
        want = max(0, min(want, len(self._pids)))
        if want == self._running:
            return
        if want < self._running:
            for pid in self._pids[want : self._running]:
                subprocess.run(["sudo", "kill", "-STOP", str(pid)], check=False)
        else:
            for pid in self._pids[self._running : want]:
                subprocess.run(["sudo", "kill", "-CONT", str(pid)], check=False)
        self._running = want

    def _watch(self):
        while not self._watch_stop.wait(0.1):
            self._resize(self._published(self._running))

    def _merge(self):
        if self._out is None:
            return
        parts = [
            path.read_text(errors="replace")
            for path in self._yaml_paths
            if path.exists()
        ]
        (self._out / "stress-ng.txt").write_text("".join(parts))
