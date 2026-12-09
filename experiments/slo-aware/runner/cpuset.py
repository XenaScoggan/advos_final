"""Exclusive cpuset partitions for the test cores.

Cpuset stops everyone you did not launch from using the test cores. taskset only limits the one process it wraps.

- linux, dyn-1, dyn-2: memcached and the side load in one partition
- linux-static, custom-static, heracles: 2 partitions, one for each workload

The partition type is "root": other userspace and unbound kernel work
leave these CPUs, and load balancing stays on.

perf, mpstat, the scheduler loader, and OS background work stay in the parent,
on the monitor CPUs. Memtier has its own partition so it cannot land on the
cores under test and the OS cannot land on the memtier cores.
"""

import subprocess
import time
from pathlib import Path
from runner.cgroups import remove_group

ROOT = Path("/sys/fs/cgroup")


def _write(path, text):
    result = subprocess.run(
        ["sudo", "tee", str(path)],
        input=text if text.endswith("\n") else text + "\n",
        text=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
        check=False,
    )
    if result.returncode != 0:
        detail = result.stderr.strip() or f"exit {result.returncode}"
        raise SystemExit(f"writing {path} failed: {detail}")


class Cpusets:
    def __init__(self):
        self._dirs = []

    def prepare(self, groups):
        """Create member cgroups. `groups` is (name, cpu list). Partition comes later."""
        self._enable()
        for stale in sorted(ROOT.glob("advos-*")):
            self._clear(stale)
        for name, cpus in groups:
            path = ROOT / name
            self._clear(path)
            subprocess.run(["sudo", "mkdir", str(path)], check=True)
            self._dirs.append(path)
            _write(path / "cpuset.mems", "0")
            _write(path / "cpuset.cpus", cpus)
            _write(path / "cpuset.cpus.exclusive", cpus)

    def add(self, name, pids):
        path = ROOT / name / "cgroup.procs"
        for pid in pids:
            _write(path, str(pid))
            cgroup = Path(f"/proc/{pid}/cgroup").read_text()
            if f"/{name}" not in cgroup.splitlines()[-1]:
                raise SystemExit(f"pid {pid} stayed in {cgroup.strip()}, not {name}")

    def seal(self):
        """Take the CPUs out of the parent once every workload is a member."""
        for path in self._dirs:
            _write(path / "cpuset.cpus.partition", "root")
            state = (path / "cpuset.cpus.partition").read_text().strip()
            if state != "root":
                raise SystemExit(f"{path.name} partition is '{state}'")

    def stop(self):
        errors = []
        for path in reversed(self._dirs):
            self._wait_empty(path)
            try:
                self._clear(path)
            except SystemExit as exc:
                errors.append(str(exc))
        self._dirs = []
        if errors:
            raise SystemExit("\n".join(errors))

    def _wait_empty(self, path):
        if not path.exists():
            return
        deadline = time.time() + 2
        while (path / "cgroup.procs").read_text().split():
            if time.time() > deadline:
                return
            time.sleep(0.05)

    def _enable(self):
        enabled = (ROOT / "cgroup.subtree_control").read_text().split()
        if "cpuset" not in enabled:
            _write(ROOT / "cgroup.subtree_control", "+cpuset")

    def _clear(self, path):
        if not path.exists():
            return
        procs = (path / "cgroup.procs").read_text().split()
        if procs:
            raise SystemExit(f"{path} still has pids {' '.join(procs)}")
        for child in sorted(item for item in path.iterdir() if item.is_dir()):
            remove_group(child)

        partition = path / "cpuset.cpus.partition"
        if partition.exists():
            state = partition.read_text().strip()
            if state.startswith(("root", "isolated")):
                _write(partition, "member")
        exclusive = path / "cpuset.cpus.exclusive"
        if exclusive.exists() and exclusive.read_text().strip():
            _write(exclusive, "\n")
        result = subprocess.run(
            ["sudo", "rmdir", str(path)],
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
        if result.returncode != 0:
            detail = result.stderr.strip() or f"exit {result.returncode}"
            raise SystemExit(f"removing {path} failed: {detail}")
