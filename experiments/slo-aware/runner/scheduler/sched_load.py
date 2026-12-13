import importlib.util
import subprocess
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
SCHED_EXT_STATE = Path("/sys/kernel/sched_ext/state")


def hooks(sched: str):
    """The runner/scheduler/<sched>.py module, or None when this scheduler has no extra launch rules."""
    if not sched or "/" in sched or sched in (".", ".."):
        return None
    path = Path(__file__).with_name(f"{sched}.py")
    if not path.is_file():
        return None
    name = "slo_sched_" + "".join(ch if ch.isalnum() else "_" for ch in sched)
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        return None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# Launch rules for schedulers without a runner/scheduler/<sched>.py hook. A scheduler with a
# hook (dyn-1, dyn-2) gets all of its options from hook.extra_args() instead, so none of
# these is added twice.
CGROUP_SCHEDS = {"custom_static", "heracles"}  # -b <BE cgroup> [-l <memcached cores>]
FEEDBACK_SCHEDS = {"heracles"}  # -f <memtier feedback file>
CORES_SCHEDS = {"heracles"}  # -c <test cores>
SIDE_SCHEDS = {"heracles"}  # -s <side-cores file>
PEAK_SCHEDS = {"heracles"}  # -p  <peak qps measured offline>, -m <memcached port>
NESTED_CGROUP_SCHEDS = {"heracles"}


class SchedLoad:
    def __init__(self):
        self.proc = None
        self._log = None

    def start(
        self,
        out: Path,
        sched: str,
        mon_cpus: str,
        feedback: Path | None = None,
        cores: int | None = None,
        side: Path | None = None,
        be_cgroup: Path | None = None,
        lc_cpus: int | None = None,
        extra: list[str] | None = None,
        peak_qps: float | None = None,
        mc_port: int | None = None,
        lc_cgroup: Path | None = None,
    ):
        if sched == "linux" or sched == "linux-static":
            return
        if "/" in sched or sched in ("", ".", ".."):
            raise SystemExit(f"invalid scheduler name {sched!r}")

        source = ROOT / "scheduler" / sched
        binary = source / "build" / f"scx_{sched}"
        subprocess.run(["make", "-C", str(source)], check=True)
        if not binary.is_file():
            raise SystemExit(f"missing {binary} after make")

        state = (
            SCHED_EXT_STATE.read_text().strip()
            if SCHED_EXT_STATE.exists()
            else "missing"
        )
        if state != "disabled":
            raise SystemExit(
                f"sched_ext state is '{state}'; stop the current scheduler first"
            )

        command = ["sudo", "taskset", "-c", mon_cpus, str(binary), *(extra or [])]
        if (
            not extra
        ):  # with a hook, extra already holds every option this scheduler takes
            if sched in FEEDBACK_SCHEDS and feedback is not None:
                command += ["-f", str(feedback)]
            if sched in CORES_SCHEDS and cores:
                command += ["-c", str(cores)]
            if sched in SIDE_SCHEDS and side is not None:
                command += ["-s", str(side)]
        if sched in CGROUP_SCHEDS:
            if be_cgroup is None:
                raise SystemExit(
                    f"{sched} needs the BE cgroup to exist before it loads"
                )
            command += ["-b", str(be_cgroup)]
            if lc_cpus:
                command += ["-l", str(lc_cpus)]
            if sched in NESTED_CGROUP_SCHEDS and lc_cgroup is not None:
                command += ["-L", str(lc_cgroup)]
        if sched in PEAK_SCHEDS and peak_qps:
            command += ["-p", str(round(peak_qps))]
            if mc_port:
                command += ["-m", str(mc_port)]
        self._log = open(out / f"scx_{sched}.txt", "w")
        # add an arguments section so that we can send to it the cgroups of memcached, gapbs, the partition etc..
        self.proc = subprocess.Popen(
            command,
            stdin=subprocess.DEVNULL,
            stdout=self._log,
            stderr=subprocess.STDOUT,
        )
        for _ in range(50):
            if (
                SCHED_EXT_STATE.exists()
                and SCHED_EXT_STATE.read_text().strip() == "enabled"
            ):
                return
            time.sleep(0.1)
        raise SystemExit(f"scx_{sched} did not attach; see {out / f'scx_{sched}.txt'}")

    def stop(self):
        proc = self.proc
        self.proc = None
        if proc is not None and proc.poll() is None:
            subprocess.run(["sudo", "kill", "-INT", str(proc.pid)], check=False)
            proc.wait()
        if self._log is not None:
            self._log.close()
            self._log = None
