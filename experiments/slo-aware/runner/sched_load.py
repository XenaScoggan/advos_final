import subprocess
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SCHED_EXT_STATE = Path("/sys/kernel/sched_ext/state")
CGROUP_SCHEDS = {"custom_static", "heracles"} #-b
FEEDBACK_SCHEDS = {"dyn-1", "heracles"}
SIDE_SCHEDS = {"dyn-1"}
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

        command = ["sudo", "taskset", "-c", mon_cpus, str(binary)]
        if sched in FEEDBACK_SCHEDS and feedback is not None:
            command += ["-f", str(feedback)]
        if sched in CORES_SCHEDS and cores:
            command += ["-c", str(cores)]
        if sched in SIDE_SCHEDS and side is not None:
            command += ["-s", str(side)]
        if sched in CGROUP_SCHEDS:
            if be_cgroup is None;
                raise SystemExit(f"{sched} needs the BE cgroup to exist before it loads")
            command += ["-b", str(be_cgroup)]
            if lc_cpus:
                command += ["-l", str(lc_cpus)]
        self._log = open(out / f"scx_{sched}.txt", "w")
        #add an arguments section so that we can send to it the cgroups of memcached, gapbs, the partition etc..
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
