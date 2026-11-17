import subprocess
import time
from pathlib import Path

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

    def start(
        self, out: Path, test_cpus: str, workload: str, options: list[str], threads: int
    ):
        binary = GAPBS / workload
        if not binary.is_file():
            raise SystemExit(f"missing {binary}")
        if isinstance(threads, bool) or not isinstance(threads, int) or threads < 1:
            raise SystemExit("gapbs thread count must be a positive integer")
        self._workload = workload
        self._log = open(out / "gapbs.txt", "w")
        self.proc = subprocess.Popen(
            [
                "sudo",
                "taskset",
                "-c",
                test_cpus,
                "env",
                # OMP_NUM_THREADS overrides the taskset sizes
                f"OMP_NUM_THREADS={threads}",
                # Line-buffer stdout. A pipe holds printf until 4 KB, and a 2-core run
                # finishes fewer than that many trials before it is killed.
                "stdbuf",
                "-oL",
                str(binary),
                *_with_trials(options),
            ],
            stdout=self._log,
            stderr=subprocess.STDOUT,
        )

    def pid(self):
        """Pid of the workload. perf stays attached until the measurement ends."""
        if self.proc is None:
            raise SystemExit("gapbs is not running")
        deadline = time.time() + 5
        while time.time() < deadline:
            if self.proc.poll() is not None:
                raise SystemExit(self._exit_message())
            found = _find(self.proc.pid, self._workload)
            if found is not None:
                return found
            time.sleep(0.05)
        raise SystemExit(
            f"gapbs did not start (pid {self.proc.pid} is {_comm(self.proc.pid) or 'gone'})"
        )

    def stop(self):
        proc = self.proc
        self.proc = None
        if proc is not None and proc.poll() is None:
            for pid in self._descendants(proc.pid):
                subprocess.run(["sudo", "kill", "-KILL", str(pid)], check=False)
            subprocess.run(["sudo", "kill", "-KILL", str(proc.pid)], check=False)
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.wait()
        if self._log is not None:
            self._log.close()
            self._log = None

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

    def _exit_message(self):
        detail = ""
        if self._log is not None:
            self._log.flush()
            text = Path(self._log.name).read_text(errors="replace").strip()
            if text:
                detail = ": " + text.splitlines()[-1]
        return f"gapbs exited {self.proc.returncode}{detail}"
