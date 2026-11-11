import json
import subprocess
from datetime import datetime
from pathlib import Path

from config.config import Config
from data.plot_gapbs import plot as plot_gapbs
from data.plot_memcached import plot as plot_memcached
from data.plot_mpstat import plot as plot_mpstat
from data.plot_perf_stat import plot as plot_perf
from data.summarize import summarize
from runner.gapbs import Gapbs
from runner.memcached import Memcached, Memtier
from runner.mpstat import Mpstat
from runner.perf import Perf, memcached_pid
from runner.sched_load import SchedLoad

HERE = Path(__file__).resolve().parents[1]


def online_cpus():
    cpus = []
    for part in Path("/sys/devices/system/cpu/online").read_text().strip().split(","):
        if "-" in part:
            start, end = part.split("-", 1)
            cpus.extend(range(int(start), int(end) + 1))
        elif part:
            cpus.append(int(part))
    return cpus


class Experiment:
    def __init__(self, config: Config):
        self.cores = config.cores
        self.sched = config.sched
        self.config = config
        self.memcached = Memcached()
        self.memtier = Memtier()
        self.gapbs = Gapbs()
        self.mpstat = Mpstat()
        self.perf = Perf()
        self.sched_load = SchedLoad()
        self._schedstats = None

    def cleanup(self):
        self.memcached.stop()
        self.gapbs.stop()
        self.mpstat.stop()
        self.perf.stop()
        self.sched_load.stop()
        self._restore_schedstats()

    def _validate_cores(self, online):
        if (
            isinstance(self.cores, bool)
            or not isinstance(self.cores, int)
            or self.cores < 1
        ):
            raise SystemExit("cores must be a positive integer")
        if self.cores >= online:
            raise SystemExit(
                f"cores must be less than {online} so mpstat and perf have a CPU left"
            )

    def _partition(self, test):
        """CPU lists for memcached and gapbs. linux-static gives each its own cores."""
        if self.sched != "linux-static":
            shared = ",".join(str(cpu) for cpu in test)
            return shared, shared
        memcached_cores = self.config.memcached_cores
        gapbs_cores = self.config.gapbs_cores
        for name, count in (
            ("memcached-cores", memcached_cores),
            ("gapbs-cores", gapbs_cores),
        ):
            if isinstance(count, bool) or not isinstance(count, int) or count < 1:
                raise SystemExit(f"{name} must be a positive integer")
        if memcached_cores + gapbs_cores != len(test):
            raise SystemExit(
                f"memcached-cores ({memcached_cores}) + gapbs-cores ({gapbs_cores}) "
                f"must equal {len(test)} test cores"
            )
        memcached = ",".join(str(cpu) for cpu in test[:memcached_cores])
        gapbs = ",".join(str(cpu) for cpu in test[memcached_cores:])
        return memcached, gapbs

    def _enable_schedstats(self):
        """sched:sched_stat_wait stays at 0 until this sysctl is on."""
        path = Path("/proc/sys/kernel/sched_schedstats")
        self._schedstats = path.read_text().strip()
        if self._schedstats == "1":
            return
        subprocess.run(
            ["sudo", "tee", str(path)],
            input=b"1\n",
            stdout=subprocess.DEVNULL,
            check=True,
        )

    def _restore_schedstats(self):
        if self._schedstats is None or self._schedstats == "1":
            return
        subprocess.run(
            ["sudo", "tee", "/proc/sys/kernel/sched_schedstats"],
            input=f"{self._schedstats}\n".encode(),
            stdout=subprocess.DEVNULL,
            check=False,
        )
        self._schedstats = None

    def _disable_smt(self):
        subprocess.run(
            ["sudo", "tee", "/sys/devices/system/cpu/smt/control"],
            input=b"off\n",
            stdout=subprocess.DEVNULL,
            check=True,
        )

    def run(self):
        self._disable_smt()
        cpus = online_cpus()
        self._validate_cores(len(cpus))
        test = cpus[: self.cores]
        monitor = cpus[self.cores :]
        test_cpus = ",".join(str(cpu) for cpu in test)
        mon_cpus = ",".join(str(cpu) for cpu in monitor)

        stamp = datetime.now().strftime("%Y-%m-%d-%Hh%M")
        out = HERE / "results" / f"{stamp}-{self.config.name}"
        out.mkdir(parents=True, exist_ok=True)
        self.config.dump(out / "config.yaml")

        self.sched_load.start(out, self.sched, mon_cpus)
        memcached_cpus, gapbs_cpus = self._partition(test)

        self.memcached.start(out, memcached_cpus, self.config.memcached_args)
        print(f"✅ Memcached server is running on cores {memcached_cpus}")

        if self.config.gapbs_enabled:
            print(f"🔄 sideload {self.config.gapbs_workload} on {gapbs_cpus}")
            self.gapbs.start(
                out, gapbs_cpus, self.config.gapbs_workload, self.config.gapbs_options
            )

        print(f"⏰ recording mpstat/perf for CPUs {test_cpus} (tools on {mon_cpus})...")
        self._enable_schedstats()
        self.mpstat.start(out, test_cpus, mon_cpus)
        perf_logs = [("memcached", out / "perf-stat-memcached.txt")]
        self.perf.start(
            out, mon_cpus, self.config.perf_args, memcached_pid(), "memcached"
        )
        if self.config.gapbs_enabled:
            perf_logs.append(("gapbs", out / "perf-stat-gapbs.txt"))
            self.perf.start(
                out, mon_cpus, self.config.perf_args, self.gapbs.pid(), "gapbs"
            )
        print("✅ Memcached client is running on HOST machine (outside this VM)")
        self.memtier.run(out, self.config.cloudlab_username, self.config.memtier_args)
        self.perf.stop()
        self.mpstat.stop()
        self.gapbs.stop()

        print("✅ done memtier, plotting mpstat...")
        plot_mpstat(out / "mpstat.txt", out / "mpstat.png", test, self.config.label)
        plot_perf(perf_logs, out / "perf-stat.png", self.config.label)
        if self.config.gapbs_enabled:
            plot_gapbs(
                out / "gapbs.txt", out / "gapbs_throughput.png", self.config.label
            )
        plot_memcached(
            out / "memtier.txt",
            out / "memcached-latency.png",
            self.config.slo_us,
            self.config.label,
        )
        (out / "metrics.json").write_text(json.dumps(summarize(out), indent=2) + "\n")
        print(f"🏁 Experiment completed, results in {out}")
