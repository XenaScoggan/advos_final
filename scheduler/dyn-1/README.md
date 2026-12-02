# dyn-1
![dyn-1](../../docs/imgs/dyn-1.png)

Dynamic scheduler made with sched_ext. Memcached and the GAPBS sideload do not take turns on a core. Whole cores move between them.

```bash
make -C scheduler/dyn-1
sudo scheduler/dyn-1/build/scx_dyn-1
```

## Who is who

The runner starts both workloads with `taskset` and does not put them in separate cgroups, so the scheduler reads `task->comm`:

| class | comm |
| --- | --- |
| SLO | `memcached`, and any `mc-*` thread (`mc-worker`, `mc-lrumaint`, ...) |
| side | `pr`, `pr_spmv`, `bc`, `bfs`, `cc`, `cc_sv`, `sssp`, `tc`, `stress-ng`, `stress-ng-matri`, `stress-ng-prime` |
| other | everything else (ssh, perf, mpstat, the loader) |

GAPBS names match exactly. Memcached also matches the `mc-` prefix, because its workers rename themselves after start. `sudo` / `taskset` / `stdbuf` are other until they exec the real binary; a rename is picked up on the next `running` or `stopping`.

## Core split

Each class has its own FIFO queue and a 1 ms slice. A core serves its own queue first.

The first N online CPUs are memcached's. N starts at a quarter of the test set (`-c / 4`) so PageRank has cores inside its taskset before the first p99 sample. It does not follow how many workers happen to be awake. Offline SMT siblings are skipped, so the cores are `0,2,4,...`.

When N changes, the cores that flipped are preempted. A core runs its own class and then unrelated tasks. It does not run the other workload while idle: PageRank stays on cores that are not in the memcached set.

### memcached core allocation
The memtier client in host node writes back the p99 latency every second. The scheduler reads the data and decides how many cores to allocate to memcached.
1. must be at least 1/4 of the test set e.g. if -c is 8, must be at least 2 cores allocated to memcached at all times
2. if p99 latency >= 50% of SLO, must have at least 1/2 of test set allocated to memcached
3. compare current p99 latency with that of 1 second ago: for each 10% of SLO in the rise, add 1 core to memcached e.g. if p99 latency rises by 20% in 1 second, add 2 cores to memcached
4. if the memcached cores stay above 70% busy for the shed window (3 seconds), add 1 core even while p99 is flat. The window then starts over, so this repeats about every 3 seconds until the set is back under the cap or the test set is full

**when can scheduler shed a core?**
1. Only when there's more than 1/4 of the test set allocated to memcached AND
2. p99 latency is below 60% of the SLO AND
3. the memcached cores have been idle enough, over a 3 second window, that the cores left behind would stay at or under 70% busy AND
4. that idle condition keeps holding for another 3 seconds. The cooldown starts when the idle window first allows the shed, and a break in it starts the wait over

p99 does not move while spare cores are still busy-waiting on nothing, so the idle check is what keeps a core in reserve. A one-second gap can fill the idle window, and the cooldown is what stops that gap from giving the core away.

### background OS jobs (kworker, ksoftirqd, etc.)
