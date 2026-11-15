# Scheduler tests (GoogleTest)

```bash
tests/run.sh --list                        # what each scheduler offers
tests/run.sh lab3-idhibhat                 # unit + integration (host tests), the default
tests/run.sh custom_static build           # does `make` in scheduler/custom_static succeed?
tests/run.sh custom_static live            # real scheduler attached in the VM (root + sched_ext)
tests/run.sh heracles full                 # everything: unit, integration, build, live
tests/run.sh --selftest                    # self-test of the live harness (no scheduler, no root)
```

`run.sh` builds `build/tests-<scheduler>/` with CMake (GoogleTest is fetched, found on the system,
or taken from `GTEST_SRC=/usr/src/googletest`). Host tests are compiled with ASan + UBSan.

## Three layers, for two kinds of scheduler

| Layer | What it checks | Runs where |
|---|---|---|
| **host** (`unit`, `integration`) | decision logic written as plain C, on the host, in milliseconds | anywhere |
| **build** | the scheduler's `Makefile` builds (BPF object, skeleton, loader) | needs `clang` + kernel tree (`LINUX_SRC`); **skipped** otherwise |
| **live** | the real scheduler attached to the real kernel under load | VM with root + sched_ext + the built loader; **skipped** otherwise |

| Kind of scheduler | host | build | live |
|---|---|---|---|
| **lab3 template** (`include/scheduler_policy.h`, e.g. `lab3-idhibhat`) | `tests/common/` contract tests + its own | yes | generic |
| **written directly in sched_ext** (`custom_static`, `heracles`, `simple`) | only what you extract into plain-C headers | yes | generic + its own |

"Skipped" is never "passed by accident": ctest reports it as Skipped with the reason.

## File layout

| Location | Applies to | Content |
|---|---|---|
| `tests/common/test_*.cc` | lab3-template schedulers | **Safety only**, through the public adapter (see "Portable vs white-box") |
| `tests/common/live_generic.cc` | every scheduler with a Makefile | attaches, stays enabled and starves nobody under 2x oversubscription, detaches on SIGINT |
| `tests/common/live_harness.h`, `live_support.h` | live tests | harness: `live::Scheduler`, `Cgroup`, `Workers`, `sample_cpus`, `runtime_ns`... |
| `tests/common/host_bpf_compat.h` | host tests of non-lab3 schedulers | kernel typedefs (`u64`, `s32`...), `time_before`, `SCX_SLICE_DFL`; force-included |
| `tests/common/build_check.sh` | build layer | runs `make -C scheduler/<name>`; exit 77 = skipped |
| `tests/selftest/` | the harness itself | runs against a fake sysfs and a fake loader, so it needs no kernel |
| `scheduler/<name>/tests/*.cc` | that scheduler only | `unit_tests`; `integration_*.cc` -> `integration_tests`; `live_*.cc` -> `live_tests` |

Files are auto-globbed: add one in `scheduler/<name>/tests/` and re-run.

## Testing a scheduler written directly in sched_ext

A `.bpf.c` file cannot be linked into a gtest binary: it calls `scx_bpf_*` helpers and goes through
the BPF verifier. So:

1. **Move decisions into a plain-C header** with no BPF helper (`scheduler/<name>/include/*.h`):
   which CPUs are LC vs BE, how many CPUs the LC partition needs given its demand and SLO slack,
   hysteresis, vtime clamping, BE throttling. Keep the `.bpf.c` as thin glue (`scx_bpf_dsq_insert`,
   maps, timers). Both the `.bpf.c` and the tests `#include` the header: the tested code is the code
   that runs. Write it with the kernel typedefs and `time_before`; for non-lab3 schedulers the test build
   force-includes `tests/common/host_bpf_compat.h`, so the header compiles unchanged on the host.
   Add whatever else a header needs to that file, but only names that mean the same on the host.
2. **Write host tests** in `scheduler/<name>/tests/test_*.cc` (`#include "your_header.h"`).
3. **Write live tests** in `scheduler/<name>/tests/live_*.cc` for what only the real kernel can tell
   (see `scheduler/custom_static/tests/live_static_partition.cc`: BE tasks stay on BE CPUs, LC tasks on LC
   CPUs, BE cannot use idle LC CPUs = the lost work conservation of the static baseline).

### Live tests

The loader is found as `scheduler/<name>/build/scx_*` (what the Makefiles produce), or `$SCHEDULER_BIN`.
`$SCHEDULER_OPS`, if set, is compared with `/sys/kernel/sched_ext/root/ops`. Build first:
`make -C scheduler/<name>`. A live test is skipped when: not root, no `/sys/kernel/sched_ext`, another
sched_ext scheduler already attached, or no built loader. They exercise a live kernel: run them in the VM,
not on a machine you care about.

Typical use of the harness:

```cpp
#include "live_support.h"
TEST(MyLive, LcLatencyUnderBeLoad) {
  REQUIRE_SCHED_EXT();
  live::Scheduler sched(live::find_scheduler_binary(SCHEDULER_DIR));
  ASSERT_TRUE(sched.start()) << sched.reason();          // waits for state == "enabled", shows the log if not
  live::Workers be; live::Cgroup cg("/sys/fs/cgroup/be"); cg.create();
  for (int i = 0; i < 8; i++) be.spawn(&cg);
  auto seen = live::sample_cpus(be.pids(), 2000);        // pid -> set of CPUs it ran on
  EXPECT_EQ(sched.stop(), 0);
}
```

## Portable vs white-box (host tests of lab3-template schedulers)

The lab3 template says of `student_load_state`, `student_service_state` and `student_queue_state`:
*"you may replace these fields"*. Their layout is each student's choice, so:

| Kind | Where | Portable? |
|---|---|---|
| **Contract tests**: only `scheduler_policy_*`, the observation/action structs and `student_queue_*` as opaque calls | `tests/common/` | **Yes**: run on every lab3 scheduler, nothing to copy |
| **White-box tests**: read private fields (`demand`, `cum_service`, `wake_credit`) or macros (`PERIOD`) | `scheduler/<name>/tests/test_load.cc`, ... | **No**: tied to one implementation, do not copy |
| **Policy tests**: public API, but encode one design (128 margin, fair-share latency...) | `scheduler/<name>/tests/test_placement.cc`, `integration_behavior.cc` | Compile anywhere, may *legitimately* fail on another design |

Rule for `tests/common/test_*.cc`: never name a field of a `student_*_state` or a template-private macro,
and never assume a constant that is one design's choice (a half-life, a margin). Common and specific tests
**add up**: everything runs and everything must pass.

Contract for the lab3 adapter (enables the common host tests): `scheduler/<name>/include/scheduler_policy.h`
provides `scheduler_policy_{init,runnable,quiescent,observe,load,running,stopping,select_cpu}` from
`lab3/policy_bridge.h`, plus `student_queue_{init,account,wake,position}` and `scheduler_policy_vtime_before`.

## Status of the schedulers in this repo

- `lab3-idhibhat`: common + own host tests, build, generic live.
- `lab3-nail`: common + own host tests, build, generic live.
- `custom_static`: static partition by cgroup. Build check, generic live, and its own partition live tests.
  No host tests until its logic is extracted into a header.
- `heracles`: currently the same static code plus latency timestamps. Build check and generic live tests
  apply today. When it becomes dynamic, add its own `live_*.cc` (SLO under overcommitment, BE throughput,
  recovered work conservation vs `custom_static`) and extract the sizing/hysteresis logic for host tests.
  Do not reuse `live_static_partition.cc` for it: a dynamic partition is *supposed* to cross that line.
- `simple`: build check and generic live tests.