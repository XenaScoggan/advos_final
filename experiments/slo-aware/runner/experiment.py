import json
import subprocess
from datetime import datetime
from pathlib import Path

from config.config import Config
from data.plot_cpu_util_heatmap import plot as plot_cpu_util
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
from runner.cpuset import Cpusets
from runner.gapbs import Gapbs
from runner.memcached import Memcached
from runner.memtier import Memtier
from runner.mpstat import Mpstat
from runner.perf import Perf, memcached_pid
from runner.sched_load import SchedLoad
from runner.stress_ng import StressNg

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
        self.stress = StressNg()
        self.mpstat = Mpstat()
        self.perf = Perf()
        self.sched_load = SchedLoad()
        self.cpusets = Cpusets()

    def cleanup(self):
        self.memcached.stop()
        self.gapbs.stop()
        self.stress.stop()
        self.mpstat.stop()
        self.perf.stop()
        self.sched_load.stop()
        self.cpusets.stop()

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
        """CPU lists for memcached and the sideload. linux-static gives each its own cores."""
        if self.sched != "linux-static":
            shared = ",".join(str(cpu) for cpu in test)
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
        memcached = ",".join(str(cpu) for cpu in test[:memcached_cores])
        side = ",".join(str(cpu) for cpu in test[memcached_cores:])
        return memcached, side

    def _disable_smt(self):
        subprocess.run(
            ["sudo", "tee", "/sys/devices/system/cpu/smt/control"],
            input=b"off\n",
            stdout=subprocess.DEVNULL,
            check=True,
        )

    def _write_sysfs(self, path, text):
        subprocess.run(
            ["sudo", "tee", str(path)],
            input=text.encode(),
            stdout=subprocess.DEVNULL,
            check=True,
        )

    def _nics(self):
        names = []
        for path in sorted(Path("/sys/class/net").iterdir()):
            if path.name != "lo" and (path / "queues").is_dir():
                names.append(path.name)
        if not names:
            raise SystemExit("no receive queues")
        return names

    def _combined_max(self, iface):
        found = subprocess.run(
            ["ethtool", "-l", iface],
            capture_output=True,
            text=True,
            check=False,
        )
        if found.returncode != 0:
            return 1
        maximum = False
        for line in found.stdout.splitlines():
            if line.startswith("Pre-set maximums"):
                maximum = True
            elif line.startswith("Current"):
                maximum = False
            elif maximum and line.strip().startswith("Combined:"):
                try:
                    return int(line.split(":", 1)[1].strip())
                except ValueError:
                    return 1
        return 1

    def _enable_rps(self, iface, cpus):
        mask = 0
        for cpu in cpus:
            mask |= 1 << cpu
        text = f"{mask:x}\n"
        queues = sorted(Path(f"/sys/class/net/{iface}/queues").glob("rx-*"))
        for path in queues:
            self._write_sysfs(path / "rps_cpus", text)
        print(f"📡 RPS {text.strip()} on {iface} ({len(queues)} queue)")

    def _msi_irqs(self, iface):
        """MSI numbers live on the PCI device, above the virtio device sysfs links to."""
        node = Path(f"/sys/class/net/{iface}").resolve()
        for parent in node.parents:
            found = parent / "msi_irqs"
            if found.is_dir():
                return found
        raise SystemExit(f"no MSI IRQs for {iface}")

    def _pin_queue_irqs(self, iface, cpus):
        wanted = {int(path.name) for path in self._msi_irqs(iface).iterdir()}
        by_index = {}
        for line in Path("/proc/interrupts").read_text().splitlines():
            parts = line.split()
            if not parts or not parts[0].rstrip(":").isdigit():
                continue
            irq = int(parts[0].rstrip(":"))
            if irq not in wanted:
                continue
            label = parts[-1]
            if "-input." not in label and "-output." not in label:
                continue
            index = int(label.rsplit(".", 1)[1])
            by_index.setdefault(index, []).append(irq)
        if not by_index:
            raise SystemExit(f"no virtio queue IRQs for {iface}")
        if max(by_index) >= len(cpus):
            raise SystemExit(f"{iface} has queue {max(by_index)} but only {len(cpus)} CPUs to pin")
        pinned = []
        for index, irqs in sorted(by_index.items()):
            cpu = cpus[index]
            for irq in irqs:
                self._write_sysfs(f"/proc/irq/{irq}/smp_affinity_list", f"{cpu}\n")
            pinned.append(f"{index}->{cpu}")
        print(f"📡 {iface} queue IRQs {', '.join(pinned)}")
        self._set_xps(iface, cpus, len(by_index))

    def _set_xps(self, iface, cpus, queues):
        """Spread memcached's CPUs across the TX queues.

        The host tap sends the next request on the queue the reply came back on.
        Boot XPS puts CPUs 0, 2 and 4 on tx-0 and tx-3 on the monitor CPUs, so
        one guest queue stays empty and both schedulers share the other two.
        """
        masks = [0] * queues
        for index, cpu in enumerate(cpus):
            masks[index % queues] |= 1 << cpu
        for index, mask in enumerate(masks):
            self._write_sysfs(
                f"/sys/class/net/{iface}/queues/tx-{index}/xps_cpus",
                f"{mask:x}\n",
            )
        print(
            f"📡 {iface} XPS "
            + ", ".join(f"{index}:{mask:x}" for index, mask in enumerate(masks))
        )

    def _setup_receive(self, rps_cpus, pin_cpus):
        """One RX queue uses RPS. Several queues get one IRQ each, and RPS stays off."""
        multi = None
        multi_max = 1
        for iface in self._nics():
            maximum = self._combined_max(iface)
            if maximum > multi_max:
                multi, multi_max = iface, maximum
        if multi is None:
            for iface in self._nics():
                self._enable_rps(iface, rps_cpus)
            return
        want = min(len(pin_cpus), multi_max)
        subprocess.run(
            ["sudo", "ethtool", "-L", multi, "combined", str(want)],
            check=True,
        )
        for path in sorted(Path(f"/sys/class/net/{multi}/queues").glob("rx-*")):
            self._write_sysfs(path / "rps_cpus", "0\n")
        self._pin_queue_irqs(multi, pin_cpus)

    def run(self, out=None):
        self._disable_smt()
        cpus = online_cpus()
        self._validate_cores(len(cpus))
        test = cpus[: self.cores]
        monitor = cpus[self.cores :]
        memcached_cpus, side_cpus = self._partition(test)
        self._setup_receive(test, [int(cpu) for cpu in memcached_cpus.split(",")])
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
        side = out / "side-cores" if self.sched == "dyn-1" else None
        self.sched_load.start(out, self.sched, mon_cpus, feedback, self.cores, side)
        side_on = self.config.gapbs_enabled or self.config.stress_enabled
        if self.sched == "linux-static":
            groups = [("advos-memcached", memcached_cpus)]
            if side_on:
                groups.append(("advos-side", side_cpus))
        else:
            groups = [("advos-test", test_cpus)]
        self.cpusets.prepare(groups)

        self.memcached.start(out, memcached_cpus, self.config.memcached_args)
        memcached_group = groups[0][0]
        self.cpusets.add(memcached_group, [memcached_pid()])
        print(f"✅ Memcached server is running on cores {memcached_cpus}")

        if self.sched == "linux-static":
            side_workers = len(side_cpus.split(","))
        elif self.sched == "dyn-1":
            # One process per core the side load can receive.
            side_workers = max(self.cores - max(self.cores // 4, 1), 1)
        else:
            side_workers = max(self.cores // 2, 1)
        side_file = side if self.sched == "dyn-1" else None
        side_group = "advos-side" if self.sched == "linux-static" else "advos-test"
        if self.config.gapbs_enabled:
            gapbs_label = (
                f"{side_workers} processes"
                if self.sched == "dyn-1"
                else f"{side_workers} threads"
            )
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

        print(f"⏰ recording mpstat/perf for CPUs {test_cpus} (tools on {mon_cpus})...")
        self.mpstat.start(out, test_cpus, mon_cpus)
        perf_logs = [("memcached", out / "perf-stat-memcached.txt")]
        self.perf.start(
            out, mon_cpus, self.config.perf_memcached_args, memcached_pid(), "memcached"
        )
        if self.config.gapbs_enabled:
            perf_logs.append(("gapbs", out / "perf-stat-gapbs.txt"))
            self.perf.start(
                out, mon_cpus, self.config.perf_sideload_args, self.gapbs.pids(), "gapbs"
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
        self.stress.stop()

        print("✅ done memtier, plotting mpstat...")
        plot_mpstat(out / "mpstat.txt", out / "mpstat.png", test, self.config.label)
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
        if self.sched == "dyn-1":
            plot_cpus(
                out / "scx_dyn-1.txt",
                out / "memcached-cpus.png",
                self.config.label,
                seconds=cpu[0],
                counts=cpu[1],
            )
        elif self.sched == "linux-static":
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
