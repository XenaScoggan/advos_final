import os
import subprocess
from pathlib import Path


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


def memcached_pid():
    found = subprocess.run(
        ["pgrep", "-n", "-x", "memcached"], capture_output=True, text=True, check=True
    )
    return int(found.stdout.strip())


class Perf:
    def __init__(self):
        self._procs = []

    def start(
        self, out: Path, mon_cpus: str, args: list[str], pid: int | list[int], name: str
    ):
        env = os.environ.copy()
        env["LC_NUMERIC"] = "C"
        pids = pid if isinstance(pid, list) else [pid]
        proc = subprocess.Popen(
            [
                "sudo",
                "taskset",
                "-c",
                mon_cpus,
                "perf",
                "stat",
                "-p",
                ",".join(str(item) for item in pids),
                "-o",
                str(out / f"perf-stat-{name}.txt"),
                *args,
            ],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=env,
        )
        self._procs.append(proc)

    def stop(self):
        procs = self._procs
        self._procs = []
        pending = []
        for proc in procs:
            if proc.poll() is not None:
                continue
            tree = _descendants(proc.pid)
            # sudo-rs does not forward the signal, so interrupt perf itself and let it flush.
            perf_pids = [pid for pid in tree if _comm(pid) == "perf"] or tree
            for pid in perf_pids:
                subprocess.run(["sudo", "kill", "-INT", str(pid)], check=False)
            pending.append((proc, tree))
        for proc, tree in pending:
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                for pid in tree:
                    subprocess.run(["sudo", "kill", "-KILL", str(pid)], check=False)
                subprocess.run(["sudo", "kill", "-KILL", str(proc.pid)], check=False)
                proc.wait()
