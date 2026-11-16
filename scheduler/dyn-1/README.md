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

The first N online CPUs are memcached's. N starts at every core the experiment handed the scheduler (`-c`, the test set) and does not follow how many workers happen to be awake. Offline SMT siblings are skipped, so the cores are `0,2,4,...`.

The experiment passes `-f` a feedback file. Each memtier realtime line writes `seq p99_us slo_us`. A p99 below 60% of the SLO gives one core to the side load. A p99 at or above 80% takes one back, up to the starting set. The scheduler log prints `slo_limit` and `p99_us`.

When N changes, the cores that flipped are preempted. A core runs its own class first. If that queue has nothing for it, it runs the other workload instead of going idle, so a task cannot sit queued for the 30s watchdog. Unrelated tasks run only after both of those queues.
