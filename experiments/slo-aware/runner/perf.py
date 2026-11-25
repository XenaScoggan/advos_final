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


# Event name -> whether this machine's perf can count it. Probed once per process.
_SUPPORTED = {}


def _event_supported(event):
    """Count `event` once on a trivial command. perf rejects names this CPU does not have
    (the AMD L2 events on an Intel node), and prints <not supported> for counters the
    machine has no hardware for (a VM without a virtual PMU)."""
    if event not in _SUPPORTED:
        env = os.environ.copy()
        env["LC_NUMERIC"] = "C"
        probe = subprocess.run(
            ["sudo", "perf", "stat", "-x", ",", "-e", event, "--", "true"],
            capture_output=True,
            text=True,
            env=env,
            check=False,
        )
        _SUPPORTED[event] = (
            probe.returncode == 0 and "<not supported>" not in probe.stderr
        )
    return _SUPPORTED[event]


def usable_args(args, name):
    """Drop the --event entries this machine cannot count, and say which. One unknown event
    makes perf exit before it measures anything, so it would cost every other counter."""
    kept, dropped = [], []
    for arg in args:
        if not arg.startswith("--event="):
            kept.append(arg)
            continue
        events = [event for event in arg.removeprefix("--event=").split(",") if event]
        usable = [event for event in events if _event_supported(event)]
        dropped.extend(event for event in events if event not in usable)
        if usable:
            kept.append("--event=" + ",".join(usable))
    if dropped:
        print(
            f"⚠️  perf stat for {name}: this machine cannot count {', '.join(dropped)}; left out"
        )
    return kept


def memcached_pid():
    found = subprocess.run(
        ["pgrep", "-n", "-x", "memcached"], capture_output=True, text=True, check=True
    )
    return int(found.stdout.strip())


class Perf:
    def __init__(self):
        self._procs = []
        self._outputs = []

    def start(
        self, out: Path, mon_cpus: str, args: list[str], pid: int | list[int], name: str
    ):
        env = os.environ.copy()
        env["LC_NUMERIC"] = "C"
        pids = pid if isinstance(pid, list) else [pid]
        args = usable_args(args, name)
        output = out / f"perf-stat-{name}.txt"
        # perf explains why it could not attach (a pid already gone, an event the
        # VM's PMU does not have) on stderr: keep it next to the counters.
        errors = open(out / f"perf-stat-{name}.err", "w")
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
                str(output),
                *args,
            ],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=errors,
            env=env,
        )
        errors.close()
        self._procs.append(proc)
        self._outputs.append((name, output, proc))

    def stop(self):
        procs = self._procs
        self._procs = []
        early = [
            (name, output)
            for name, output, proc in self._outputs
            if proc.poll() is not None
        ]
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
        self._report(early)

    def _report(self, early):
        """Say which perf runs left no counters, and why, instead of failing later in a plot."""
        outputs = self._outputs
        self._outputs = []
        for name, output, _proc in outputs:
            has_counters = output.is_file() and "task-clock" in output.read_text(
                errors="replace"
            )
            errors = output.with_suffix(".err")
            if has_counters:
                if errors.is_file() and not errors.read_text(errors="replace").strip():
                    errors.unlink()
                continue
            why = errors.read_text(errors="replace").strip() if errors.is_file() else ""
            when = (
                "exited before the measurement ended"
                if (name, output) in early
                else "wrote no counters"
            )
            print(f"⚠️  perf stat for {name} {when}: {output.name} is missing or empty")
            for line in (why or "(perf printed nothing)").splitlines()[-5:]:
                print(f"     {line}")
