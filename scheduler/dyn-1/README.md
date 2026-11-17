# dyn-1

Bare-bones sched_ext scheduler. Memcached and the GAPBS side load do not take turns on a core. Whole cores move between them.

```bash
make -C scheduler/dyn-1
sudo scheduler/dyn-1/build/scx_dyn-1
```

The experiment loader picks this up with `sched: dyn-1`.

## Who is who

The runner starts both workloads with `taskset` and does not put them in separate cgroups, so the scheduler reads `task->comm`:

| class | comm |
| --- | --- |
| SLO | `memcached`, and any `mc-*` thread (`mc-worker`, `mc-lrumaint`, ...) |
| side | `pr`, `pr_spmv`, `bc`, `bfs`, `cc`, `cc_sv`, `sssp`, `tc` |
| other | everything else (ssh, perf, mpstat, the loader) |

GAPBS names match exactly. Memcached also matches the `mc-` prefix, because its workers rename themselves after start. `sudo` / `taskset` / `stdbuf` are other until they exec the real binary; a rename is picked up on the next `running` or `stopping`.

## Core split

Each class has its own FIFO queue and a 1 ms slice. A core serves its own queue first.

The first N online CPUs are memcached's. N starts at a quarter of the test set (`-c / 4`) so PageRank has cores inside its taskset before the first p99 sample. It does not follow how many workers happen to be awake. Offline SMT siblings are skipped, so the cores are `0,2,4,...`.

The experiment passes `-f` a feedback file and `-s` a side-core file. Each memtier realtime line writes `seq p99_us slo_us`, about once a second. `-s` receives the cores left for the side load whenever that count changes. The scheduler reconsiders the core count every 100 ms from the latest p99, so a p99 that stays high or low keeps moving one core each 100 ms. A p99 below 60% of the SLO gives one core to the side load, down to a quarter of the test set kept for memcached. A p99 at or above half the SLO jumps Memcached back to at least half the test set on that same step, and shedding stops at that half while p99 stays there. A p99 at or above 80% takes one core back. A rise over the last three seconds takes one core back for every 10% of the SLO in that rise, on the sample that shows the rise. Either way Memcached stops at the full test set. The scheduler log prints `slo_limit` and `p99_us` every 100 ms.

When N changes, the cores that flipped are preempted. A core runs its own class and then unrelated tasks. It does not run the other workload while idle: PageRank stays on cores that are not in the memcached set.
