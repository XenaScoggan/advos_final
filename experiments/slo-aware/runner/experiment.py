import os
import shlex
import signal
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]
ROOT = HERE.parents[1]
MEMTIER_SCRIPT = "~/code/advos_final/experiments/slo-aware/runner/run_memtier.sh"
SSH_KEY = Path.home() / ".ssh" / "vm_to_host"


def online_cpus():
    cpus = []
    for part in Path("/sys/devices/system/cpu/online").read_text().strip().split(","):
        if "-" in part:
            start, end = part.split("-", 1)
            cpus.extend(range(int(start), int(end) + 1))
        elif part:
            cpus.append(int(part))
    return cpus


def python_bin():
    venv = ROOT / ".venv" / "bin" / "python"
    return venv if venv.is_file() else Path(sys.executable)


def listening(port):
    output = subprocess.run(["ss", "-ltn"], capture_output=True, text=True, check=False).stdout
    return f":{port} " in output


def wait_until(predicate, attempts=50):
    for _ in range(attempts):
        if predicate():
            return True
        time.sleep(0.1)
    return False


class Experiment:
    def __init__(self, cores, sched, config):
        self.cores = cores
        self.sched = sched
        self.config = config
        self.memcached = None
        self._memcached_log = None
        self.mpstat = None
        self.perf = None
        self._mpstat_file = None

    def cleanup(self):
        subprocess.run(["sudo", "pkill", "-x", "memcached"], check=False,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self._stop_mpstat()
        self._stop_perf()

    def _stop_mpstat(self):
        proc = self.mpstat
        self.mpstat = None
        if proc is not None and proc.poll() is None:
            proc.send_signal(signal.SIGTERM)
            proc.wait()
        if self._mpstat_file is not None:
            self._mpstat_file.close()
            self._mpstat_file = None
        if self._memcached_log is not None:
            self._memcached_log.close()
            self._memcached_log = None

    def _stop_perf(self):
        proc = self.perf
        self.perf = None
        if proc is not None and proc.poll() is None:
            subprocess.run(["sudo", "kill", "-INT", str(proc.pid)], check=False)
            proc.wait()

    def run(self):
        subprocess.run(
            ["sudo", "tee", "/sys/devices/system/cpu/smt/control"],
            input=b"off\n",
            stdout=subprocess.DEVNULL,
            check=True,
        )
        cpus = online_cpus()
        if self.cores < 1:
            raise SystemExit("cores must be a positive integer")
        if self.cores >= len(cpus):
            raise SystemExit(
                f"cores must be less than {len(cpus)} so mpstat and perf have a CPU left"
            )
        test = cpus[: self.cores]
        monitor = cpus[self.cores :]
        test_cpus = ",".join(str(cpu) for cpu in test)
        mon_cpus = ",".join(str(cpu) for cpu in monitor)

        stamp = datetime.now().strftime("%Hh%M-%d-%m-%Y")
        out = HERE / "results" / f"{stamp}-{self.sched}"
        out.mkdir(parents=True, exist_ok=True)

        self._start_memcached(test_cpus, self.config.port)
        print(f"✅ Memcached server is running on cores {test_cpus}")
        print(f"⏰ recording mpstat/perf for CPUs {test_cpus} (tools on {mon_cpus})...")
        self._start_monitors(out, test_cpus, mon_cpus)
        print("✅ Memcached client is running on HOST machine (outside this VM)")
        self._run_memtier(out, self.config.memtier_args)
        self._stop_perf()
        self._stop_mpstat()

        print("✅ done memtier, plotting mpstat...")
        py = str(python_bin())
        subprocess.run(
            [py, str(HERE / "metrics" / "plot_mpstat.py"),
             str(out / "mpstat-memtier.txt"), str(out / "mpstat-memtier.png"), test_cpus],
            check=True,
        )
        subprocess.run([py, str(HERE / "metrics" / "summarize.py"), str(out)], check=True)
        print(f"🏁 Experiment completed, results in {out}")

    def _start_memcached(self, out, test_cpus, port):
        subprocess.run(["sudo", "systemctl", "stop", "memcached"], check=False,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(["sudo", "pkill", "-x", "memcached"], check=False,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if not wait_until(lambda: not listening(port)):
            raise SystemExit(f"port {port} stayed busy after stopping memcached")
        self._memcached_log = open(out / "memcached.txt", "w")
        self.memcached = subprocess.Popen(
            ["sudo", "taskset", "-c", test_cpus, "memcached",
             "-u", "memcache", "-p", str(port), "-m", "1024", "-t", "4"],
            stdout=self._memcached_log,
            stderr=subprocess.STDOUT,
        )
        if not wait_until(lambda: listening(port)):
            raise SystemExit(f"memcached did not start listening on port {port}")

    def _start_monitors(self, out, test_cpus, mon_cpus):
        server = subprocess.run(
            ["pgrep", "-n", "-x", "memcached"], capture_output=True, text=True, check=True
        ).stdout.strip()
        self._mpstat_file = open(out / "mpstat-memtier.txt", "w")
        env = os.environ.copy()
        env["LC_NUMERIC"] = "C"
        self.mpstat = subprocess.Popen(
            ["taskset", "-c", mon_cpus, "mpstat", "-P", test_cpus, "1"],
            stdout=self._mpstat_file,
            stderr=subprocess.DEVNULL,
            env=env,
        )
        self.perf = subprocess.Popen(
            ["sudo", "taskset", "-c", mon_cpus, "perf", "stat", "-p", server,
             "-o", str(out / "perf-stat-memtier.txt"),
             "-e", "task-clock,context-switches,cpu-migrations,page-faults"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            env=env,
        )

    def _run_memtier(self, out, args):
        remote = " ".join([MEMTIER_SCRIPT, *(shlex.quote(arg) for arg in args)])
        log = open(out / "memtier.txt", "w")
        try:
            ssh = subprocess.run(
                ["ssh", "-i", str(SSH_KEY), f"{self.config.cloudlab_username}@10.0.2.2", remote],
                stdout=log,
                stderr=subprocess.STDOUT,
            )
        finally:
            log.close()
        if ssh.returncode != 0:
            raise SystemExit(f"memtier exited {ssh.returncode}, see {out / 'memtier.txt'}")
