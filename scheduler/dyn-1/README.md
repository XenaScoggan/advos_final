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

`runnable` / `quiescent` track how many tasks of each class are awake. The first N online CPUs are memcached's, where N is the memcached runnable count. Offline SMT siblings are skipped, so the cores are `0,2,4,...` rather than `0,1,2,...`. N is at least 2, so a gap between requests does not give every test core to PageRank. The highest online CPU is never given to memcached. The experiment lays cores out the same way: test cores are the lowest online ids, monitor cores are the highest.

When N changes, the cores that flipped are preempted. A core does not pull from the other workload's queue. Unrelated tasks run there only when that core's own queue is empty.
