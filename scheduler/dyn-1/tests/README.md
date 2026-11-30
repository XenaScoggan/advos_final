# dyn-1 tests

```bash
tests/run.sh dyn-1          # host tests (113), anywhere, in a few seconds
tests/run.sh dyn-1 live     # in the VM, as root, after `make -C scheduler/dyn-1`
tests/run.sh dyn-1 full     # host + build check + live
```

## The idea: test the real sources, not a copy

Both halves of dyn-1 are compiled **unchanged** into the test binary:

| Real source | Seam that includes it | What is faked |
|---|---|---|
| `scx_dyn1.c` (loader, controller, report) | `seam/loader_seam.c` | libbpf maps, `<scx/common.h>`, the skeleton, `/sys/.../cpu/online`, `/proc/stat`, `usleep`, `clock_gettime` |
| `scx_dyn1.bpf.c` (the scheduler itself) | `seam/bpf_seam.c` | a single-threaded sched_ext kernel: maps, DSQs, cpumasks, task storage, `scx_bpf_*` kfuncs |

The seams contain no scheduler logic. If someone edits `scx_dyn1.c` or `scx_dyn1.bpf.c`, these tests test the
new code automatically. If a new kfunc or map is used, the seam fails to compile or aborts with a clear message:
add it to `seam/bpf_stubs/scx/common.bpf.h` / `seam/bpf_seam.c` (or `seam/stubs/` for libbpf calls).

What the fake kernel does **not** model: concurrency, real preemption, the BPF verifier. The verifier is covered
by `tests/run.sh dyn-1 build` (`make`) and by the `-n` live test; real behaviour under load by the live tests.

## Files

| File | Covers |
|---|---|
| `test_dyn1_loader.cc` | start-up (`-c`, floor = quarter, half, first limit), `-h` / `-n` / unknown option, the `-s` side-cores file (atomic, only on change), the main loop, the report line and its compatibility with `experiments/slo-aware/data/plot_cpus.py` |
| `test_dyn1_controller.cc` | every rule of the README's "memcached core allocation": floor, jump to half at 50 %, +1 core per 10 % rise over 1 s, +1 per tick at 80 %, shedding below 60 % without crossing half while p99 >= 50 % and only when idle headroom and the cooldown both allow it, one extra core per window while the current set stays over the utilization cap, unusable feedback lines; random-feedback invariants |
| `test_dyn1_bpf.cc` | classification by comm, first N online CPUs (SMT siblings skipped, floor enforced in the kernel, only flipped CPUs kicked), runnable gauges across exec/rename, wake-up placement, enqueue (pinned kthreads, 200 ms batches), dispatch isolation, and a randomized run checking memcached and GAPBS never land on each other's cores |
| `slo_traits.h` | opts dyn-1 into the common live SLO contract (`tests/common/live_slo_contract.cc`) |
| `tests.cmake` | builds the two seams and links them into `unit_tests` |

The tests were checked against 25 deliberately broken copies of the two sources (wrong thresholds, prefix
matching, offline CPUs counted, a memcached core pulling GAPBS, ...): every one makes at least one test fail.