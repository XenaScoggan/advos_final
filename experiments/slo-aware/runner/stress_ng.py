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
        self._lock = threading.Lock()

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
                "stdbuf",
                "-oL",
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
        # The watcher can still be inside a slow sudo on the first run after boot.
        # Take the lock before signalling so it cannot STOP a worker again while
        # stress-ng is trying to write its counters.
        self._watch_stop.set()
        with self._lock:
            pass
        watcher = self._watcher
        self._watcher = None
        if watcher is not None:
            watcher.join(timeout=2)
        procs = self._procs
        self._procs = []
        for proc in procs:
            if proc.poll() is not None:
                continue
            # sudo stops itself when a worker is stopped. Continuing sudo then
            # makes it tear the session down before stress-ng writes counters.
            # Continue and interrupt stress-ng first, and wake sudo only after.
            tree = _descendants(proc.pid)
            parents = [pid for pid in tree if _comm(pid) == "stress-ng"]
            if not parents and _comm(proc.pid) == "stress-ng":
                parents = [proc.pid]
            workers = [
                pid
                for pid in list(self._pids) + tree
                if _comm(pid).startswith("stress-ng-")
            ]
            for pid in parents + workers:
                self._signal(pid, "CONT")
            for pid in parents:
                self._signal(pid, "INT")
            deadline = time.time() + 10
            while any(self._alive(pid) for pid in parents) and time.time() < deadline:
                for pid in parents + workers:
                    if self._state(pid).startswith("T"):
                        self._signal(pid, "CONT")
                time.sleep(0.05)
            self._signal(proc.pid, "CONT")
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                for pid in parents + workers:
                    self._signal(pid, "KILL")
                self._signal(proc.pid, "KILL")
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

    def _alive(self, pid):
        return Path(f"/proc/{pid}").exists()

    def _state(self, pid):
        try:
            return Path(f"/proc/{pid}/stat").read_text().split()[2]
        except OSError:
            return ""

    def _signal(self, pid, sig):
        if not Path(f"/proc/{pid}").exists():
            return
        subprocess.run(
            ["sudo", "kill", f"-{sig}", str(pid)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )

    def _resize(self, want):
        with self._lock:
            if self._watch_stop.is_set():
                return
            want = max(0, min(want, len(self._pids)))
            if want == self._running:
                return
            if want < self._running:
                for pid in self._pids[want : self._running]:
                    self._signal(pid, "STOP")
            else:
                for pid in self._pids[self._running : want]:
                    self._signal(pid, "CONT")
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
