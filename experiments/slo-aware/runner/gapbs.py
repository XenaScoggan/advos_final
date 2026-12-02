import subprocess
import threading
import time
from pathlib import Path

from runner.cgroups import privileged

GAPBS = Path.home() / "code" / "gapbs"
# gapbs run has to outlive memtier; the process is killed when the measurement stops.
TRIALS = "100000"


def _comm(pid):
    try:
        return Path(f"/proc/{pid}/comm").read_text().strip()
    except OSError:
        return ""


def _find(root, name):
    if _comm(root) == name:
        return root
    found = subprocess.run(
        ["pgrep", "-P", str(root)],
        capture_output=True,
        text=True,
        check=False,
    )
    for part in found.stdout.split():
        child = _find(int(part), name)
        if child is not None:
            return child
    return None


def _with_trials(options):
    kept = []
    skip = False
    for arg in options:
        if skip:
            skip = False
            continue
        if arg == "-n":
            skip = True
            continue
        if arg.startswith("-n") and arg != "-n":
            continue
        kept.append(arg)
    return [*kept, "-n", TRIALS]


class Gapbs:
    def __init__(self):
        self.proc = None
        self._log = None
        self._workload = None
        self._procs = []
        self._logs = []
        self._log_paths = []
        self._pids = []
        self._running = 0
        self._side = None
        self._out = None
        self._started = None
        self._watch_stop = threading.Event()
        self._watcher = None

    def start(
        self,
        out: Path,
        test_cpus: str,
        workload: str,
        options: list[str],
        threads: int,
        side_cores: Path | None = None,
        cgroup: Path | None = None,
    ):
        binary = GAPBS / workload
        if not binary.is_file():
            raise SystemExit(f"missing {binary}")
        if isinstance(threads, bool) or not isinstance(threads, int) or threads < 1:
            raise SystemExit("gapbs thread count must be a positive integer")
        self._workload = workload
        self._out = out
        self._side = side_cores
        # A side-core file means one single-thread process per slot. Otherwise
        # one process uses the whole OpenMP team, for a fixed core set.
        count = threads if side_cores is not None else 1
        omp = 1 if side_cores is not None else threads
        for index in range(count):
            path = out / ("gapbs.txt" if count == 1 else f"gapbs-{index}.txt")
            log = open(path, "w")
            command = [
                "taskset",
                "-c",
                test_cpus,
                "env",
                f"OMP_NUM_THREADS={omp}",
                # Line-buffer stdout. A pipe holds printf until 4 KB, and a
                # short run finishes fewer trials than that before it is killed.
                "stdbuf",
                "-oL",
                str(binary),
                *_with_trials(options),
            ]
            # now the command is modified by privileged to account for the cgroup
            command = privileged(command, cgroup)
            # Own process group, same session, so sudo keeps this terminal and
            # the cached ticket. When sudo stops itself because a bfs child was
            # stopped, that stop is not the shell's foreground job.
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
            self._log_paths.append(path)
        self.proc = self._procs[0]
        self._log = self._logs[0]
        self._pids = [self._await_pid(proc) for proc in self._procs]
        self._running = len(self._pids)
        if side_cores is not None:
            for proc, path in zip(self._procs, self._log_paths):
                self._await_trial(proc, path)
            self._resize(self._published(len(self._pids)))
            self._started = time.monotonic()
            self._watcher = threading.Thread(target=self._watch, daemon=True)
            self._watcher.start()

    def pid(self):
        """Pid of the workload. perf stays attached until the measurement ends."""
        pids = self.pids()
        return pids[0]

    def pids(self):
        if not self._pids:
            if self.proc is None:
                raise SystemExit("gapbs is not running")
            self._pids = [self._await_pid(self.proc)]
        return list(self._pids)

    def stop(self):
        self._watch_stop.set()
        watcher = self._watcher
        self._watcher = None
        if watcher is not None:
            watcher.join(timeout=2)
        procs = self._procs
        self._procs = []
        self.proc = None
        for proc in procs:
            if proc.poll() is None:
                for pid in self._descendants(proc.pid):
                    subprocess.run(["sudo", "kill", "-KILL", str(pid)], check=False)
                subprocess.run(["sudo", "kill", "-KILL", str(proc.pid)], check=False)
        for proc in procs:
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.wait()
        for log in self._logs:
            log.close()
        self._logs = []
        self._log = None
        self._merge()

    def _await_pid(self, proc):
        deadline = time.time() + 5
        while time.time() < deadline:
            if proc.poll() is not None:
                raise SystemExit(self._exit_message(proc))
            found = _find(proc.pid, self._workload)
            if found is not None:
                return found
            time.sleep(0.05)
        raise SystemExit(
            f"gapbs did not start (pid {proc.pid} is {_comm(proc.pid) or 'gone'})"
        )

    def _await_trial(self, proc, path):
        """The first trial line means the graph is built and resident."""
        deadline = time.time() + 120
        while time.time() < deadline:
            if proc.poll() is not None:
                raise SystemExit(self._exit_message(proc))
            if "Trial Time:" in path.read_text(errors="replace"):
                return
            time.sleep(0.05)
        raise SystemExit(f"gapbs pid {proc.pid} did not finish building the graph")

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
        if self._out is None or len(self._log_paths) < 2:
            return
        elapsed = 0.0 if self._started is None else time.monotonic() - self._started
        parts = [path.read_text(errors="replace") for path in self._log_paths]
        (self._out / "gapbs.txt").write_text(
            f"# processes={len(self._log_paths)} elapsed_s={elapsed:.3f}\n"
            + "".join(parts)
        )

    def _descendants(self, pid):
        found = subprocess.run(
            ["pgrep", "-P", str(pid)],
            capture_output=True,
            text=True,
            check=False,
        )
        tree = []
        for part in found.stdout.split():
            child = int(part)
            tree.extend(self._descendants(child))
            tree.append(child)
        return tree

    def _exit_message(self, proc):
        detail = ""
        for path in self._log_paths:
            if not path.exists():
                continue
            text = path.read_text(errors="replace").strip()
            if text:
                detail = ": " + text.splitlines()[-1]
                break
        return f"gapbs exited {proc.returncode}{detail}"
