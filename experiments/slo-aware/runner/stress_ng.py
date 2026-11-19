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
        self._cpus = None
        self._stressor = None
        self._generation = []
        self._on_spawn = None
        self._watch_stop = threading.Event()
        self._watcher = None
        self._lock = threading.Lock()

    def start(
        self,
        out: Path,
        test_cpus: str,
        workload: str,
        workers: int,
        side_cores,
        on_spawn=None,
    ):
        stressor = STRESSORS.get(workload)
        if stressor is None:
            names = ", ".join(STRESSORS)
            raise SystemExit(f"unknown stress-ng workload {workload!r} (use {names})")
        if isinstance(workers, bool) or not isinstance(workers, int) or workers < 1:
            raise SystemExit("stress-ng worker count must be a positive integer")
        self._out = out
        self._cpus = test_cpus
        self._stressor = stressor
        self._side = side_cores
        self._on_spawn = on_spawn
        self._generation = [0] * workers
        for index in range(workers):
            self._spawn(index, fresh_log=True)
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
        procs = [proc for proc in self._procs if proc.poll() is None]
        self._procs = []
        # One wait for every worker. A per-process 10 s timeout was ~30 s.
        self._request_exit(procs)
        deadline = time.time() + 1
        while time.time() < deadline and any(proc.poll() is None for proc in procs):
            time.sleep(0.02)
        stuck = []
        for proc in procs:
            if proc.poll() is None:
                stuck.extend(self._family(proc))
                stuck.append(proc.pid)
        self._signal_many(stuck, "KILL")
        for proc in procs:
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

    def _signal(self, pid, sig):
        self._signal_many([pid], sig)

    def _signal_many(self, pids, sig):
        live = [str(pid) for pid in pids if Path(f"/proc/{pid}").exists()]
        if not live:
            return
        subprocess.run(
            ["sudo", "kill", f"-{sig}", *live],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )

    def _family(self, proc):
        tree = _descendants(proc.pid)
        parents = [pid for pid in tree if _comm(pid) == "stress-ng"]
        if not parents and _comm(proc.pid) == "stress-ng":
            parents = [proc.pid]
        workers = [pid for pid in tree if _comm(pid).startswith("stress-ng-")]
        return parents + workers

    def _workers(self, proc):
        return [pid for pid in self._family(proc) if _comm(pid).startswith("stress-ng-")]

    def _request_exit(self, procs):
        """Wake every worker and pull it out of the current prime.

        The first SIGALRM only sets a flag that prime checks after the current
        number. A second one, after the handler has returned, jumps out of that
        call. SIGINT tells the parent to write the counters.
        """
        family = []
        parents = []
        workers = []
        for proc in procs:
            if proc.poll() is not None:
                continue
            members = self._family(proc)
            family.extend(members)
            parents.extend(pid for pid in members if _comm(pid) == "stress-ng")
            workers.extend(self._workers(proc))
        self._signal_many(family, "CONT")
        self._signal_many(workers, "ALRM")
        time.sleep(0.05)
        self._signal_many(workers, "ALRM")
        self._signal_many(parents, "INT")

    def _resize(self, want):
        with self._lock:
            if self._watch_stop.is_set():
                return
            want = max(0, min(want, len(self._pids)))
            if want == self._running:
                return
            if want < self._running:
                # Finish together so one slow prime does not stall each slot.
                leaving = [
                    self._procs[index]
                    for index in range(want, self._running)
                    if self._procs[index].poll() is None
                ]
                self._request_exit(leaving)
                deadline = time.time() + 0.5
                while time.time() < deadline and any(
                    proc.poll() is None for proc in leaving
                ):
                    time.sleep(0.02)
                for proc in leaving:
                    if proc.poll() is None:
                        self._signal_many(self._workers(proc), "STOP")
            else:
                for index in range(self._running, want):
                    proc = self._procs[index]
                    if proc.poll() is not None:
                        self._spawn(index, fresh_log=False)
                        if self._on_spawn is not None:
                            self._on_spawn([self._pids[index]])
                    else:
                        self._signal(self._pids[index], "CONT")
            self._running = want

    def _watch(self):
        while not self._watch_stop.wait(0.1):
            self._resize(self._published(self._running))

    def _spawn(self, index, fresh_log):
        generation = self._generation[index]
        self._generation[index] += 1
        log_path = self._out / f"stress-ng-{index}.txt"
        yaml_path = self._out / f"stress-ng-{index}-{generation}.yaml"
        log = open(log_path, "w" if fresh_log else "a")
        command = [
            "sudo",
            "taskset",
            "-c",
            self._cpus,
            "stdbuf",
            "-oL",
            "stress-ng",
            f"--{self._stressor}",
            "1",
            "--timeout",
            "0",
            "--metrics-brief",
            "--yaml",
            str(yaml_path),
        ]
        # Own process group when a worker will be stopped, same as GAPBS.
        if self._side is not None:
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
        if index == len(self._procs):
            self._procs.append(proc)
            self._logs.append(log)
            self._pids.append(self._await_worker(proc))
        else:
            self._logs[index].close()
            self._procs[index] = proc
            self._logs[index] = log
            self._pids[index] = self._await_worker(proc)
        self._yaml_paths.append(yaml_path)

    def _merge(self):
        if self._out is None:
            return
        parts = [
            path.read_text(errors="replace")
            for path in self._yaml_paths
            if path.exists()
        ]
        (self._out / "stress-ng.txt").write_text("".join(parts))
