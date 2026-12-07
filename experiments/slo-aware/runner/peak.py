"""
Offline peak-qps measurement for the heracles scheduler.
Before loading the heracles scheduler, this program runs memcached using default linux EEVDF scheduler with no side load. We gradually increase the request rate until memcached inevitably violates the SLO.

"""

import csv
import hashlib
import json
import os
import socket
import threading
import time
from datetime import datetime
from pathlib import Path

from runner.cpuset import ROOT as CGROUP_ROOT
from runner.memcached import _port
from runner.perf import memcached_pid

# file where results will be sent to
PEAK_FILE = Path(__file__).resolve().parents[1] / "peak_qps.json"

# headroom is how high we will ramp up the requests, relative to the actual scenario we will play. Start fraction should be small so we are sure that we begin below a max qps
HEADROOM = 2.0
START_FRACTION = 0.05
RAMP_FACTOR = 1.25
# we need the SLO to be held for a number of consecutive seconds to ensure that the peak qps isn't a fluke
# we choose 8 seconds because it is also below the 15s time interval we use between increases request rates. Since heracles polls every 15 seconds I used this same time in the request rate measurements so that peak_load and the eventual load represent the same time interval
STEP_SECONDS = 15
# THE FOLLOWING VALUES CAN BE EMPIRICALLY TUNED
WINDOW = 8
# inside our window we don't want too much variation of the qps otherwise it is meaningless
# for example, if the window straddles two ramp steps, the qps varies greatly, we can't determine which is the peak qps
STEADY = 0.15

MARGIN = 0.95


def memcached_ops(port):
    # open a TCP connection for the port given
    with socket.create_connection(("127.0.0.1", port), timeout=1) as conn:
        # send a stats command, receive the reply in chunks of 4096 bytes
        conn.sendall(b"stats\r\n")
        reply = b""
        while not reply.endswith(b"END\r\n"):
            chunk = conn.recv(4096)
            if not chunk:
                break
            reply += chunk
    stats = {}
    for line in reply.decode(errors="replace").splitlines():
        parts = line.split()
        # each line given by STAT has the title, followed by a number
        # we want to collect values of cmd_get and cmd_set (this is the total number of requests that memcached received)
        if len(parts) == 3 and parts[0] == "STAT":
            stats[parts[1]] = parts[2]

    try:
        return int(stats["cmd_get"]) + int(stats["cmd_set"])
    except (KeyError, ValueError):
        raise OSError("no cmd_get/cmd_set in stats reply")


class PeakSampler:
    def __init__(self, port, feedback, csv_path):
        # port gives the memcachced port, feedback is where p99 is published
        # csv path will contain the peak qps
        # a thread is required because we will be polling memcached and the feedback file while running memtier which gives requests
        self.port = port
        self.feedback = Path(feedback)
        self.csv_path = Path(csv_path)
        self._stop = threading.Event()
        self._thread = None

    def start(self):
        # begin a thread that plays _run at the same time as memtier which sends requests
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def stop(self):
        self._stop.set()
        thread = self._thread
        self._thread = None
        if thread is not None:
            thread.join(timeout=3)

    def _read_feedback(self):
        try:
            seq, p99, slo = self.feedback.read_text().split()
            return int(seq), int(p99), int(slo)
        except (OSError, ValueError):
            return None

    def _run(self):
        last_seq = 0
        previous = None

        with open(self.csv_path, "w", newline="") as handle:
            out = csv.writer(handle)
            # read the feedback file
            out.writerow(["t", "seq", "p99_us", "slo_us", "qps"])
            while not self._stop.wait(0.05):
                sample = self._read_feedback()
                if sample is None or sample[0] == last_seq:
                    continue
                seq, p99, slo = sample
                last_seq = seq
                try:
                    # for each read of feedback, we get the total number of requests memcached received
                    ops = memcached_ops(self.port)
                except OSError:
                    previous = None
                    continue
                now = time.monotonic()
                # only a new value if a valid previous exists and current values have changed
                if previous is not None and now > previous[0] and ops >= previous[1]:
                    # requests per second over the computed interval. Then write in the table along with the p99 value at that time
                    qps = (ops - previous[1]) / (now - previous[0])
                    out.writerow([f"{now:.3f}", seq, p99, slo, f"{qps:.1f}"])
                    handle.flush()
                previous = (now, ops)

    def find_peak(csv_path, window=WINDOW):
        # over the given window, we find the highest qps value that still met the SLO
        rows = []
        with open(csv_path, newline="") as handle:
            # DictReader reads csv file as a dictionary (column names are the key for each row)
            for row in csv.DictReader(handle):
                rows.append(
                    (
                        int(row["seq"]),
                        int(row["p99_us"]),
                        int(row["slo_us"]),
                        float(row["qps"]),
                    )
                )
        if len(rows) < window:
            # we need a minimum of samples otherwise result is invalid
            raise SystemExit(f"peak: only {len(rows)} samples, need at least {window}")

        best = None
        # will contain the SLO-violating qps means
        failing = []
        for index in range(len(rows) - window + 1):
            chunk = rows[index : index + window]
            # chunk[-1][0] is sequence number of last row in the chunk, chunk[0][0] is seq number of the first. We need exactly window-1 distinct samples. Lower values means repeats
            if chunk[-1][0] - chunk[0][0] != window - 1:
                continue
            qps = [row[3] for row in chunk]
            mean = sum(qps) / window
            # check that the qps is steady enough throughout the window
            if mean <= 0 or max(qps) - min(qps) > STEADY * mean:
                continue
            # check that the new measurement has no slo violations, and if the new mean is greater than the best we found so far, we replace the best to eventually get the largest possible qps
            if max(row[1] for row in chunk) <= chunk[0][2]:
                if best is None or mean > best:
                    best = mean
            else:
                failing.append(mean)
        # no qps was found: possibly no steady enough, WINDOW long window
        if best is None:
            raise SystemExit(f"peak: no steady {window}-second window met the SLO")

        # return the peak qps. Also return whether any of the failing qps have a higher mean than best. If it is the case than we can stop. A false indicates that there may be non-failing tests for higher qps values, so we need to continue
        return best, any(mean > best for mean in failing)

    def _key(cores, slo_us, memcached_args, memtier_args):
        """The peak depends on all of these, so a change in any of them re-measures."""
        blob = json.dumps([memcached_args, memtier_args], default=str)
        digest = hashlib.sha1(blob.encode()).hexdigest()[:8]

        return f"cores={cores},slo_us={slo_us},args={digest}"

    # for the particular args and cores given during an experiment, get the peak_qps found, stored in PEAK_FILE
    def _lookup(key):
        try:
            entry = json.loads(PEAK_FILE.read_text()).get(key)
        except (OSError, ValueError):
            return None
        return float(entry["peak_qps"] if entry else None)

    def _store(key, peak_qps):
        try:
            data = json.loads(PEAK_FILE.read_text())
        except (OSError, ValueError):
            data = {}
            data[key] = {
                "peak_qps": round(peak_qps),
                "measured": datetime.now().isoformat(timespec="seconds"),
            }
            # write to temp then replace the file (COW)
            temporary = PEAK_FILE.with_suffix(".tmp")
            temporary.write_text(json.dumps(data, indent=2) + "\n")
            temporary.replace(PEAK_FILE)

    # using the segment from scenario.py, we construct the ramp_scenario that we need to send to memtier to run
    def _ramp_scenario(base):
        # each segment in the scenario is either rising or falling, so the max is either at start or end. Out of all the segments in the scenario, find the largest one and set as the top
        top = max(
            max(segment["start_rate"], segment["end_rate"])
            for segment in base["memtier_rate"]
        )

        if top <= 0:
            raise SystemExit("peak: the scenario offers no load to size the ramp from")
        # in order to have good measure of qps relative to what our scenario will give, we give double of what the max requests the scenario will produce
        ceiling = top * HEADROOM
        segments = []
        rate = ceiling * START_FRACTION
        while True:
            segments.append(
                {
                    "start_rate": round(rate),
                    "end_rate": round(rate),
                    "duration_ms": STEP_SECONDS * 1000,
                }
            )

            if rate >= ceiling:
                break
            # increase rate exponentially, peak precision matters less the higher the value
            rate = min(rate * RAMP_FACTOR, ceiling)
        return {
            "name": "peak-ramp",
            "memtier_rate": segments,
            "max_ops_per_memtier": base["max_ops_per_memtier"],
        }

    def ensure_peak(exp, out, test_cpus, memtier_cpus, memtier_group):
        # the function that is actually run during the start of an experiment
        # runs before the BPF loader

        config = exp.config

        if config.slo_us <= 0:
            raise SystemExit("peak : slo_us must be positive to measure the peak")
            key = _key(
                exp.cores, config.slo_us, config.memcached_args, config.memtier_args
            )

            # we can choose to remeasure the peak to verify it is correct
            # otherwise get the peak from the key produced
            peak = None if os.environ.get("REMEASURE_PEAK") else _lookup(key)

            if peak is not None:
                print(f"Found peak QPS {peak:.0f} from {PEAK_FILE.name} ({key})")
            else:
                print("Measuring peak QPS...")
                peak_out = Path(out) / "peak"
                peak_out.mkdir(parents=True, exist_ok=True)
                feedback = peak_out / "slo-feedback"
                samples = peak_out / "samples.csv"

                # create sampler
                sampler = PeakSampler(_port(config.memcached_args), feedback, samples)

            # same procedure as in experiment.py
            try:
                # prepare cpus
                exp.cpusets.prepare(
                    [("advos-test", test_cpus), (memtier_group, memtier_cpus)]
                )
                # memcached receive all cpus (test_cpus) for the peak load test
                exp.memcached.start(peak_out, test_cpus, config.memcached_args)
                exp.cpusets.add("advos-test", [memcached_pid()])
                exp.cpusets.seal()
                # start sampling, and run memtier which produces memcached requests
                sampler.start()
                exp.memtier.run(
                    peak_out,
                    config.memtier_args,
                    _ramp_scenario(config.scenario),
                    memtier_cpus,
                    CGROUP_ROOT / memtier_group,
                    feedback,
                    config.slo_us,
                )
            finally:
                sampler.stop()
                exp.memcached.stop()
                exp.cpusets.stop()
            best, knee = find_peak(samples)
            # add a margin for safety. If the peak is measured as larger than it is, heracles may allow SLO violations by going over the actual peak
            peak = best * MARGIN

            print(
                f"New peak QPS : best steady {best:.0f}, using {peak:.0f} ({MARGIN:.0%})"
            )

            if knee:
                _store(key, peak)
            else:
                print(
                    "No steady window at a higher QPS missed the slow. Raise HEADROOM, or memtier clients are the bottleneck."
                )

            (Path(out) / "peak-qps.txt").write_text(f"{peak:.0f}\n")

            return peak
