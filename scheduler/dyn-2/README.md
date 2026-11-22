# dyn-2

Dynamic sched_ext scheduler for memcached (SLO) vs. GAPBS / stress-ng (side load).

```bash
make -C scheduler/dyn-2
sudo scheduler/dyn-2/build/scx_dyn-2 -c 8 -f FEEDBACK -s SIDE_FILE
tests/run.sh dyn-2            # host tests (add GTEST_SRC=... if GoogleTest cannot be downloaded)
tests/run.sh dyn-2 live       # in the VM, as root, after make
```

## Design (target)

| Part | dyn-1 | dyn-2 |
| --- | --- | --- |
| Signal | memtier p99 from the host, 1 s windows, polled every 100 ms | memcached run-queue delay + core utilisation, measured in BPF |
| Controller | userspace thresholds (50/60/80 %, +1 per 10 % rise, 3 s shed cooldown) | `include/dyn2_controller.h` from a 1 ms `bpf_timer`: grow fast, shrink after 50 calm ms |
| p99 file (`-f`) | the only input | safety net: p99 >= SLO takes every core, >= 80 % blocks shrinking |
| Idle memcached cores | stay idle (floor of c/4 reserved) | lent to the side load with a short slice, preempted when memcached wakes |

## Status

| Step | State |
| --- | --- |
| 1. Skeleton: dyn-1 copied and renamed, runner accepts any `dyn-*` | done: behaviour identical to dyn-1 |
| 2. Measure queueing delay and utilisation, print them in the report line | todo |
| 3. In-kernel controller (`include/dyn2_controller.h` + `bpf_timer`) | header + 27 host tests done; not wired into `scx_dyn2.bpf.c` yet |
| Tests | 142 host tests pass (`tests/run.sh dyn-2`), under ASan + UBSan |
| 4. Borrowing with preemption (`include/dyn2_placement.h`) | todo |

## Files

| File | Role |
| --- | --- |
| `scx_dyn2.bpf.c` | the scheduler (step 1: dyn-1's code) |
| `scx_dyn2.c` | loader: `-c`, `-f`, `-s`, `-n`, report line `slo_cpus= slo_limit=` read by `plot_cpus.py` |
| `include/dyn2_controller.h` | controller step, plain C, shared by the BPF code and the tests |
| `tests/test_controller.cc` | every rule of the new controller + a randomized invariant check (27 tests) |
| `tests/test_dyn2_bpf.cc`, `tests/test_dyn2_loader.cc` | ported from dyn-1: the real `scx_dyn2.bpf.c` / `scx_dyn2.c` compiled against fakes in `tests/seam/` |
| `tests/test_dyn2_legacy_controller.cc` | ported from dyn-1: the userspace threshold controller. **Delete at step 3**, when the controller moves into the kernel |
| `tests/seam/`, `tests/tests.cmake`, `tests/dyn2_loader_fixture.h` | the fake kernel / libbpf and the build glue (no policy in them: keep them, extend them) |
| `tests/slo_traits.h` | opts into the common live contracts C1/C2 (flip `partition_cores` at step 4) |

### Differences from dyn-1's copy of the seam

- The loader seam has a fake `CLOCK_MONOTONIC` (one tick = 100 ms), so the 3 s shed cooldown can be tested;
  `seam_reset()` also resets `last_shed_ms`. dyn-1's tests predate the cooldown and expected one shed per tick:
  5 of them fail on dyn-1 itself. Here they check the cooldown (and were checked against two mutants of it).
- `seam_note_attach()` counted nothing (`fake_attaches;`), and `loader_seam.h` tested `_cplusplus` instead of
  `__cplusplus`. Both fixed.

### When the seam must grow

- Step 3: `bpf_timer_init` / `bpf_timer_set_callback` / `bpf_timer_start` in `seam/bpf_stubs/scx/common.bpf.h`
  and `seam/bpf_seam.c`, plus a way for a test to fire the timer.
- Step 4: any new map (the fake map table holds 16) and the borrow path's kfuncs. Rewrite the tests that assert
  strict partitioning (`AMemcachedCoreNeverPullsGapbsEvenWhenItHasNothingElse`, the never-share property).