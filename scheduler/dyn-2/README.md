# dyn-2

Dynamic sched_ext scheduler for memcached (SLO) next to a GAPBS / stress-ng side load. It keeps dyn-1's
mechanisms (classes by comm, the first N online CPUs are memcached's, pinned background jobs batched on side
cores) and changes how N is chosen and what memcached's idle cores do.

```bash
make -C scheduler/dyn-2
sudo scheduler/dyn-2/build/scx_dyn-2 -c 8 -F 2 -f FEEDBACK
GTEST_SRC=... tests/run.sh dyn-2          # host tests (GTEST_SRC only if GoogleTest cannot be downloaded)
tests/run.sh dyn-2 live                   # in the VM, as root, after make
```

## Design

| | dyn-1 | dyn-2 |
| --- | --- | --- |
| Signal | memtier p99, measured on the host, 1 s windows | memcached's **queueing delay** (runnable → running) and **core utilisation**, measured in BPF |
| Who decides N | userspace loader, every 100 ms, threshold rules | **the kernel**, from a `bpf_timer` every 1 ms (`controller.h`) |
| p99 file (`-f`) | the only input | safety net: p99 ≥ SLO takes every core, p99 ≥ 80 % of it blocks giving cores back |
| Idle memcached cores | stay idle | **lent** to the side load with a 200 µs slice, **reclaimed** by preemption when memcached waits (`borrowing.h`) |
| Spare side processes | SIGSTOPped by the runner | all keep running (borrowing on); stopped as in dyn-1 (borrowing off) |

### Step 3: the controller (`controller.h`, `include/dyn2_controller.h`)

Every period the timer callback turns the period's sums into a signal and takes one step:

| Rule | Behaviour |
| --- | --- |
| grow fast | delay > 50 µs, or utilisation > 80 % → add one core per 50 µs of delay (at least one), this period |
| shrink slowly | delay < 10 µs **and** utilisation < 40 % for 50 periods in a row → give back one core |
| hold | anything in between resets the calm count |
| safety net | p99 ≥ SLO → every core; p99 ≥ 80 % of SLO → never shrink |
| bounds | floor ≤ N ≤ min(-c, online CPUs) |

Delay is measured from `runnable` (wake-up) or `enqueue` / still-runnable `stopping` (put back after a
slice or a preemption) to `running`. Busy time is `running` → `stopping`. Only memcached tasks are measured.
Every number and decision is in `include/dyn2_controller.h`, plain C shared with the host tests.

### Step 4: borrowing (`borrowing.h`)

- **lend**: a memcached core with nothing of its own and no unclassified task takes one task from the side
  queue, while the controller says memcached is comfortable (`lend_ok`: delay ≤ 50 µs, utilisation ≤ 80 %,
  p99 < 80 % of the SLO). The borrower's slice is cut to `-W` (200 µs).
- **wake**: a side task queued while no side core is idle wakes an idle memcached core to borrow it.
- **reclaim**: a memcached task woken (or pushed off a core that stopped being memcached's) while no memcached
  core is idle preempts one borrower (`SCX_KICK_PREEMPT`); that core is marked leaving so the next wake-up
  picks another one. A memcached task whose slice just ended on its own core does not preempt anyone.
- Memcached never runs on a side core. With `-w 0` nothing here happens and dyn-2 partitions like dyn-1.
- An idle memcached core is also woken for a queued memcached task (dyn-1 relies on `select_cpu` for that,
  which misses a task requeued after its core was taken away).

## Options

| Flag | Default | Meaning | experiment yaml (`experiment.config...`) |
| --- | --- | --- | --- |
| `-c N` | online CPUs | test-set size, the most memcached can get | `experiment.cores` |
| `-F N` | 1 (runner: a quarter of `-c`) | fewest memcached cores | `dyn-2.floor` |
| `-f FILE` | none | memtier `seq p99_us slo_us`, for the safety net | always passed by the runner |
| `-s FILE` | none | side-cores file, rewritten when N changes | passed only with borrowing off |
| `-w 0\|1` | 1 | borrowing | `dyn-2.borrowing.enabled` |
| `-W US` | 200 | borrow slice | `dyn-2.borrowing.slice-us` |
| `-P US` | 1000 | controller period (≥ 100) | `dyn-2.controller.period-us` |
| `-D US` / `-d US` | 50 / 10 | delay to grow / below which cores may be given back | `dyn-2.controller.delay-high-us` / `delay-low-us` |
| `-U PCT` / `-u PCT` | 80 / 40 | utilisation to grow / below which cores may be given back | `dyn-2.controller.util-high-pct` / `util-low-pct` |
| `-K MS` | 50 | calm time before one core is given back | `dyn-2.controller.calm-ms` |
| `-b 0\|1`, `-B MS` | 1, 200 | batching of pinned background jobs, as dyn-1 | top-level `batch-background-jobs` (shared with dyn-1) |

## Report line (every 100 ms)

`slo_runnable= side_runnable= other_runnable= slo_cpus= slo_limit= p99_us= slo_us= delay_us= util_pct= lend=
periods= enq_slo= enq_side= enq_other= local= batch_switches= batch_jobs= borrows= preempts= dt_ms=100`

`slo_cpus` / `slo_limit` / `dt_ms` are what `plot_cpus.py` reads, so the CPU plots work as for dyn-1.
`delay_us`, `util_pct` and `lend` are the controller's last period; `borrows` / `preempts` are totals.

## Files

| File | Role |
| --- | --- |
| `scx_dyn2.bpf.c` | the scheduler: dyn-1's callbacks plus the controller and borrowing hooks |
| `shared.h` | maps, classes, stats (dyn-1's plus `cpu_running`, `slo_guard`, `ctrl_report`) |
| `placement.h` | the first N online CPUs are memcached's (dyn-1's, called only when N changes) |
| `batching.h` | dyn-1's background-job batching, unchanged |
| `controller.h` | step 3 glue: measurement, `bpf_timer`, applying the decision |
| `borrowing.h` | step 4: lend, wake, reclaim |
| `include/dyn2_controller.h` | every controller decision, plain C |
| `include/dyn2_abi.h` | map value types shared by the BPF side and the loader |
| `scx_dyn2.c` | loader: options → rodata, `-f` → `slo_guard`, `slo_limit` → `-s` file, report line |

## Tests (187 host tests, ASan + UBSan)

| File | What |
| --- | --- |
| `test_controller.cc` | `include/dyn2_controller.h`: every rule, window → signal, lending, a randomized invariant check |
| `test_dyn2_bpf.cc` | dyn-1's BPF tests, ported, with borrowing **off**: dyn-2 must place and queue tasks like dyn-1 |
| `test_dyn2_ctrl_bpf.cc` | step 3 in the real `.bpf.c`: timer, delay / utilisation measurement, the decision applied |
| `test_dyn2_borrow_bpf.cc` | step 4 in the real `.bpf.c`: lend, wake, reclaim, off, and a randomized invariant check |
| `test_dyn2_loader.cc` | the real loader: options, safety-net forwarding, side file, report line, lifecycle |
| `slo_traits.h` | opts into the shared live contracts: `partitions_cores = false` (borrowing), `dynamic = false` |

`tests/seam/` is dyn-1's fake kernel, extended with a fake `bpf_timer` (`bseam_fire_timer()` runs one period),
`p->scx.slice`, the new maps and rodata, and 8-byte-aligned task storage.

## Not verified here

The host tests run the real sources against a fake kernel, and the BPF object compiles with clang's BPF
backend, but nothing here ran the in-kernel verifier. Check on the VM, with `make` and the live tests:

- the verifier accepts the timer callback calling `assign_cores()` (`scx_bpf_get_online_cpumask`,
  `scx_bpf_kick_cpu` from timer context; `scx_central` does the same kind of calls);
- writing `p->scx.slice` from `running` (sched_ext allows BPF writes to `slice`);
- the controller thresholds: starting points, to tune on the `changing` scenario with the
  `delay_us` / `util_pct` report fields next to memtier's p99.