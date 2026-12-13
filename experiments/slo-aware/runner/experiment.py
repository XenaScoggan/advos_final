import json
from datetime import datetime
from pathlib import Path

from config.config import Config
from data.plot_cpu_util_heatmap import plot as plot_cpu_util
from data.plot_cpus import has_cpu_reports
from data.plot_cpus import plot as plot_cpus
from data.plot_gapbs import plot as plot_gapbs
from data.plot_memcached import plot as plot_memcached
from data.plot_memtier import parse_throughput
from data.plot_memtier import plot as plot_memtier
from data.plot_mpstat import plot as plot_mpstat
from data.plot_overlay import cpu_series
from data.plot_overlay import plot as plot_overlay
from data.plot_perf_stat import plot as plot_perf
from data.plot_stress_ng import plot as plot_stress
from data.summarize import summarize
from runner.cgroups import Cgroups
from runner.cpuset import ROOT as CGROUP_ROOT
from runner.cpuset import Cpusets
from runner.gapbs import Gapbs
from runner.memcached import Memcached, _port
from runner.memtier import Memtier
from runner.mpstat import Mpstat
from runner.peak import ensure_peak
from runner.perf import Perf, memcached_pid
from runner.scheduler.sched_load import (
    CGROUP_SCHEDS,
    PEAK_SCHEDS,
    NESTED_CGROUP_SCHEDS,
    SchedLoad,
    hooks,
)
from runner.stress_ng import StressNg
from runner.vm import disable_smt, online_cpus, setup_receive, virtio_nics

HERE = Path(__file__).resolve().parents[1]

PARTITIONED = ("linux-static", "custom_static")
# One core stays with perf, mpstat, and the scheduler loader. Memtier takes every
# online CPU after the test set, still in its own exclusive cpuset.
MONITOR_CORES = 1
MEMTIER_GROUP = "advos-memtier"


class Experiment:
    def __init__(self, config: Config):
        self.cores = config.cores
        self.sched = config.sched
        self.config = config
        self.memcached = Memcached()
        self.memtier = Memtier()
        self.gapbs = Gapbs()
        self.stress = StressNg()
        self.mpstat = Mpstat()
        self.mpstat_memtier = Mpstat()
        self.perf = Perf()
        self.sched_load = SchedLoad()
        self.cpusets = Cpusets()
        self.cgroups = Cgroups()

    def cleanup(self):
        self.memcached.stop()
        self.gapbs.stop()
        self.stress.stop()
        self.mpstat.stop()
        self.mpstat_memtier.stop()
        self.perf.stop()
        self.sched_load.stop()
        self.cgroups.destroy()
        self.cpusets.stop()

    def _validate_cores(self, online):
        if (
            isinstance(self.cores, bool)
            or not isinstance(self.cores, int)
            or self.cores < 1
        ):
            raise SystemExit("cores must be a positive integer")
        need = self.cores + MONITOR_CORES
        if need >= online:
            raise SystemExit(
                f"need at least {need + 1} online CPUs "
                f"({self.cores} test + 1 memtier + {MONITOR_CORES} for perf/mpstat), "
                f"have {online}"
            )

    def _partition(self, test):
        """CPU lists for memcached and gapbs. linux-static gives each its own cores."""
        shared = ",".join(str(cpu) for cpu in test)
        # we now check for both static partition. Use tests if not static
        if self.sched not in PARTITIONED:
            return shared, shared

        memcached_cores = self.config.memcached_cores
        if self.config.stress_enabled:
            side_name, side_cores = "stress-ng-cores", self.config.stress_cores
        else:
            side_name, side_cores = "gapbs-cores", self.config.gapbs_cores
        for name, count in (
            ("memcached-cores", memcached_cores),
            (side_name, side_cores),
        ):
            if isinstance(count, bool) or not isinstance(count, int) or count < 1:
                raise SystemExit(f"{name} must be a positive integer")
        if memcached_cores + side_cores != len(test):
            raise SystemExit(
                f"memcached-cores ({memcached_cores}) + {side_name} ({side_cores}) "
                f"must equal {len(test)} test cores"
            )
        # split enforced by BPF during custom_static
        if self.sched == "custom_static":
            return shared, shared

        memcached = ",".join(str(cpu) for cpu in test[:memcached_cores])
        side = ",".join(str(cpu) for cpu in test[memcached_cores:])
        return memcached, side

    def run(self, out=None):
        disable_smt()
        cpus = online_cpus()
        self._validate_cores(len(cpus))
        test = cpus[: self.cores]
        client = cpus[self.cores : -MONITOR_CORES]
        monitor = cpus[-MONITOR_CORES:]
        memcached_cpus, side_cpus = self._partition(test)
        nics = virtio_nics()
        if nics:
            setup_receive(test, [int(cpu) for cpu in memcached_cpus.split(",")])
        else:
            print("📡 local memcached; no virtio NIC to pin")
        test_cpus = ",".join(str(cpu) for cpu in test)
        memtier_cpus = ",".join(str(cpu) for cpu in client)
        mon_cpus = ",".join(str(cpu) for cpu in monitor)

        if out is None:
            stamp = datetime.now().strftime("%Y-%m-%d-%Hh%M")
            out = HERE / "results" / f"{stamp}-{self.config.name}"
        else:
            out = Path(out)
        out.mkdir(parents=True, exist_ok=True)
        self.config.dump(out / "config.yaml")

        # measure the peak qps in the case of heracles, given test_cpus for the test itself, memtier_cpus the cpus given to the client calling requests on memcached
        peak_qps = None
        if self.sched in PEAK_SCHEDS:
            peak_qps = ensure_peak(self, out, test_cpus, memtier_cpus, MEMTIER_GROUP)

        feedback = out / "slo-feedback"
        hook = hooks(self.sched)
        extra = hook.extra_args(self.config, self.cores, out) if hook else []

        side_on = self.config.gapbs_enabled or self.config.stress_enabled
        if self.sched == "linux-static":
            groups = [("advos-memcached", memcached_cpus)]
            if side_on:
                groups.append(("advos-side", side_cpus))
        else:
            groups = [("advos-test", test_cpus)]
        groups.append((MEMTIER_GROUP, memtier_cpus))
        # we create the cgroups before the loader opens, since it must read the BE id
        lc_cgroup = be_cgroup = None
        nested = self.sched in NESTED_CGROUP_SCHEDS
        # in the case of heracles we use a different parents than the root, advos-test
        if nested:
            self.cpusets.prepare(groups)
            lc_cgroup, be_cgroup = self.cgroups.create(CGROUP_ROOT / groups[0][0])
        elif self.sched in CGROUP_SCHEDS:
            lc_cgroup, be_cgroup = self.cgroups.create()

        # Heracles republishes the BE core count. One single-thread process per
        # test core covers any allocation above the old cores//2 OpenMP team;
        # the side file stops the ones past the current count.
        if self.sched == "linux-static":
            side_workers = len(side_cpus.split(","))
            side_file = None
            side_unit = "threads"
        elif hook:
            side_workers = hook.side_workers(self.config, self.cores)
            side_file = hook.side_path(out)
            side_unit = hook.side_unit()
        elif self.sched == "heracles":
            side_workers = self.cores
            side_file = out / "side-cores"
            side_unit = "processes"
        else:
            side_workers = max(self.cores // 2, 1)
            side_file = None
            side_unit = "threads"
        if nested:
            side_group = "advos-test/be"
        else:
            side_group = "advos-side" if self.sched == "linux-static" else "advos-test"

        self.sched_load.start(
            out,
            self.sched,
            mon_cpus,
            feedback=feedback,
            cores=self.cores,
            side=side_file,
            be_cgroup=be_cgroup,
            lc_cpus=self.config.memcached_cores,
            extra=extra,
            peak_qps=peak_qps,
            mc_port=_port(self.config.memcached_args),
            lc_cgroup=lc_cgroup,
        )
        if not nested:
            self.cpusets.prepare(groups)

        self.memcached.start(out, memcached_cpus, self.config.memcached_args, lc_cgroup)
        if nested:
            memcached_group = "advos-test/lc"
        else:
            memcached_group = groups[0][0]
        self.cpusets.add(memcached_group, [memcached_pid()])

        print(f"✅ Memcached server is running on cores {memcached_cpus}")

        if self.config.gapbs_enabled:
            gapbs_label = f"{side_workers} {side_unit}"
            print(
                f"🔄 sideload {self.config.gapbs_workload} on {side_cpus} "
                f"({gapbs_label})"
            )
            self.gapbs.start(
                out,
                side_cpus,
                self.config.gapbs_workload,
                self.config.gapbs_options,
                side_workers,
                side_file,
                be_cgroup,
            )
            self.cpusets.add(side_group, self.gapbs.pids())
        if self.config.stress_enabled:
            print(
                f"🔄 sideload {self.config.stress_workload} on {side_cpus} "
                f"({side_workers} workers)"
            )
            self.stress.start(
                out,
                side_cpus,
                self.config.stress_workload,
                side_workers,
                side_file,
                on_spawn=lambda pids: self.cpusets.add(side_group, pids),
            )
            self.cpusets.add(side_group, self.stress.pids())
        self.cpusets.seal()
        for name, cpus in groups:
            print(f"🔒 exclusive cpuset {name} on {cpus}")

        print(
            f"⏰ recording mpstat/perf for CPUs {test_cpus} "
            f"and memtier {memtier_cpus} (tools on {mon_cpus})..."
        )
        self.mpstat.start(out, test_cpus, mon_cpus)
        self.mpstat_memtier.start(out, memtier_cpus, mon_cpus, "mpstat-memtier.txt")
        perf_logs = [("memcached", out / "perf-stat-memcached.txt")]
        self.perf.start(
            out, mon_cpus, self.config.perf_memcached_args, memcached_pid(), "memcached"
        )
        if self.config.gapbs_enabled:
            perf_logs.append(("gapbs", out / "perf-stat-gapbs.txt"))
            self.perf.start(
                out,
                mon_cpus,
                self.config.perf_sideload_args,
                self.gapbs.pids(),
                "gapbs",
            )
        if self.config.stress_enabled:
            perf_logs.append(("stress-ng", out / "perf-stat-stress-ng.txt"))
            self.perf.start(
                out,
                mon_cpus,
                self.config.perf_sideload_args,
                self.stress.pids(),
                "stress-ng",
            )
        print(f"✅ memtier on cores {memtier_cpus}")
        self.memtier.run(
            out,
            self.config.memtier_args,
            self.config.scenario,
            memtier_cpus,
            CGROUP_ROOT / MEMTIER_GROUP,
            feedback,
            self.config.slo_us,
        )
        self.perf.stop()
        self.mpstat.stop()
        self.mpstat_memtier.stop()
        # Spare workers are SIGSTOPped, and a dynamic scheduler may be using every
        # core for memcached. Detach first so those workers can run and write counters.
        self.sched_load.stop()
        self.gapbs.stop()
        self.stress.stop()

        print("✅ done memtier, plotting metrics...")
        plot_mpstat(out / "mpstat.txt", out / "mpstat.png", test, self.config.label)
        plot_mpstat(
            out / "mpstat-memtier.txt",
            out / "mpstat-memtier.png",
            client,
            f"{self.config.label} (memtier)",
        )
        plot_cpu_util(out / "mpstat.txt", out / "cpu-util.png", self.config.label)
        plot_perf(perf_logs, out / "perf-stat.png", self.config.label)
        if self.config.gapbs_enabled:
            plot_gapbs(
                out / "gapbs.txt", out / "gapbs_throughput.png", self.config.label
            )
        if self.config.stress_enabled:
            plot_stress(
                out / "stress-ng.txt",
                out / "stress-ng_throughput.png",
                self.config.label,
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
        report = out / f"scx_{self.sched}.txt"
        if self.sched not in PARTITIONED and has_cpu_reports(report):
            plot_cpus(
                report,
                out / "memcached-cpus.png",
                self.config.label,
                seconds=cpu[0],
                counts=cpu[1],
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
            self.cores,
        )
        (out / "metrics.json").write_text(json.dumps(summarize(out), indent=2) + "\n")
        print(f"🏁 Experiment completed, results in {out}")
