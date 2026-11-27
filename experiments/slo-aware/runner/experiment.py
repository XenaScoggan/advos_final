import json
import subprocess
from datetime import datetime
from pathlib import Path

from config.config import Config
from data.plot_cpus import plot as plot_cpus
from data.plot_gapbs import plot as plot_gapbs
from data.plot_memcached import plot as plot_memcached
from data.plot_memtier import parse_throughput
from data.plot_memtier import plot as plot_memtier
from data.plot_mpstat import plot as plot_mpstat
from data.plot_overlay import cpu_series
from data.plot_overlay import plot as plot_overlay
from data.plot_perf_stat import plot as plot_perf
from data.summarize import summarize
from runner.gapbs import Gapbs
from runner.memcached import Memcached
from runner.memtier import Memtier
from runner.mpstat import Mpstat
from runner.perf import Perf, memcached_pid
from runner.sched_load import SchedLoad, CGROUP_SCHEDS, SIDE_SCHEDS
from runner.cgroups import Cgroups

HERE = Path(__file__).resolve().parents[1]

PARTITIONED = ("linux-static", "custom_static")

CPU_LOG_SCHEDS = ("dyn-1", "heracles")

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
        self.cgroups = Cgroups()

    def cleanup(self):
        self.memcached.stop()
        self.gapbs.stop()
        self.mpstat.stop()
        self.perf.stop()
        self.sched_load.stop()
        self.cgroups.destroy()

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
        shared = ",".join(str(cpu) for cpu in test)
        #we now check for both static partition. Use tests if not static
        if self.sched not in PARTITIONED:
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
        #split enforced by BPF during custom_static
        if self.sched == "custom_static":
            return shared, shared
            
        memcached = ",".join(str(cpu) for cpu in test[:memcached_cores])
        gapbs = ",".join(str(cpu) for cpu in test[memcached_cores:])
        return memcached, gapbs

    def _disable_smt(self):
        subprocess.run(
            ["sudo", "tee", "/sys/devices/system/cpu/smt/control"],
            input=b"off\n",
            stdout=subprocess.DEVNULL,
            check=True,
        )

    def run(self, out=None):
        self._disable_smt()
        cpus = online_cpus()
        self._validate_cores(len(cpus))
        test = cpus[: self.cores]
        monitor = cpus[self.cores :]
        test_cpus = ",".join(str(cpu) for cpu in test)
        mon_cpus = ",".join(str(cpu) for cpu in monitor)

        if out is None:
            stamp = datetime.now().strftime("%Y-%m-%d-%Hh%M")
            out = HERE / "results" / f"{stamp}-{self.config.name}"
        else:
            out = Path(out)
        out.mkdir(parents=True, exist_ok=True)
        self.config.dump(out / "config.yaml")

        feedback = out / "slo-feedback"
        side = out / "side-cores" if self.sched in SIDE_SCHEDS else None
        
        #we create the cgroups before the loader opens, since it must read the BE id
        lc_cgroup = be_cgroup = None
        if self.sched in CGROUP_SCHEDS:
            lc_cgroup, be_cgroup = self.cgroups.create()
        memcached_cpus, gapbs_cpus = self._partition(test)
        
        #added partition and cgroup as parameters to the loader
        self.sched_load.start(out, self.sched, mon_cpus, feedback, self.cores, side, be_cgroup, self.config.memcached_cores,)
        
        self.memcached.start(out, memcached_cpus, self.config.memcached_args, lc_cgroup)
        print(f"✅ Memcached server is running on cores {memcached_cpus}")

        if self.config.gapbs_enabled:
            side_file = None
            if self.sched == "linux-static":
                gapbs_threads = len(gapbs_cpus.split(","))
                gapbs_label = f"{gapbs_threads} threads"
            elif self.sched == "custom_static":
                gapbs_threads = self.config.gapbs_cores
                gapbs_label = f"{gapbs_threads} threads, BE cgroup"
            elif self.sched == "heracles":
            #same number of gapbs threads as in dyn_1: one single-thread process per core
                gapbs_threads = max(self.cores - max(self.cores // 4, 1), 1)
                gapbs_label = f"{gapbs_threads} threads, BE cgroup"
            elif self.sched == "dyn-1":
                # One single-thread process per core the side load can receive.
                floor = max(self.cores // 4, 1)
                gapbs_threads = max(self.cores - floor, 1)
                side_file = side
                gapbs_label = f"{gapbs_threads} processes"
            else:
                gapbs_threads = max(self.cores // 2, 1)
                gapbs_label = f"{gapbs_threads} threads"
            print(
                f"🔄 sideload {self.config.gapbs_workload} on {gapbs_cpus} "
                f"({gapbs_label})"
            )
            self.gapbs.start(
                out,
                gapbs_cpus,
                self.config.gapbs_workload,
                self.config.gapbs_options,
                gapbs_threads,
                side_file,
                be_cgroup,
            )

        print(f"⏰ recording mpstat/perf for CPUs {test_cpus} (tools on {mon_cpus})...")
        self.mpstat.start(out, test_cpus, mon_cpus)
        perf_logs = [("memcached", out / "perf-stat-memcached.txt")]
        self.perf.start(
            out, mon_cpus, self.config.perf_args, memcached_pid(), "memcached"
        )
        if self.config.gapbs_enabled:
            perf_logs.append(("gapbs", out / "perf-stat-gapbs.txt"))
            self.perf.start(
                out, mon_cpus, self.config.perf_args, self.gapbs.pids(), "gapbs"
            )
        print("✅ Memcached client is running on HOST machine (outside this VM)")
        self.memtier.run(
            out,
            self.config.cloudlab_username,
            self.config.memtier_args,
            self.config.scenario,
            feedback,
            self.config.slo_us,
        )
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
        plot_memtier(
            out / "memtier.txt", out / "memtier-throughput.png", self.config.label
        )
        end = parse_throughput(out / "memtier.txt")[0][-1]
        cpu = cpu_series(self.sched, out, end, self.config.memcached_cores)
        if self.sched in CPU_LOG_SCHEDS:
            plot_cpus(
                out / f"scx_{self.sched}.txt", out / "memcached-cpus.png", self.config.label,
            )
        elif self.sched in PARTITIONED:
            plot_cpus(
                None,
                out / "memcached-cpus.png",
                self.config.label,
                count=self.config.memcached_cores,
                until=end,
            )
        plot_overlay(
            out / "memtier.txt",
            out / "overlay.png",
            self.config.slo_us,
            self.config.label,
            cpu,
        )
        (out / "metrics.json").write_text(json.dumps(summarize(out), indent=2) + "\n")
        print(f"🏁 Experiment completed, results in {out}")
