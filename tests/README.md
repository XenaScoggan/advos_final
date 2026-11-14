# Scheduler tests (GoogleTest)

```bash
tests/run.sh --list                       # which schedulers can be tested
tests/run.sh lab3-idhibhat                # everything
tests/run.sh lab3-idhibhat unit           # or: integration
```

`run.sh` builds `build/tests-<scheduler>/` with CMake (GoogleTest is fetched automatically)
and compiles the tests against `scheduler/<scheduler>/include/` with ASan + UBSan.

## What runs for a scheduler

| Location | Applies to | Content |
|---|---|---|
| `tests/common/` | every scheduler that satisfies the contract below | **Safety only**: API sanity, contract invariants, simulator soak (no INVALID, cpuperf <= scale, CPU <= 100 %) |
| `scheduler/<name>/tests/*.cc` | that scheduler only | white-box unit tests of its own code (`unit_tests` target) |
| `scheduler/<name>/tests/integration_*.cc` | that scheduler only | its behaviour: fairness, latency, partitioning... (`integration_tests` target) |

Common and specific tests **add up**: everything runs and everything must pass, nothing overrides
anything. Hence the rule: `tests/common/` holds only what is true for *any* policy. Anything that
describes a policy goal (equal shares, interactive-first, LC beats best-effort...) belongs in the
scheduler's own folder. Files are auto-globbed: add one and re-run.

## Portable vs white-box tests (important when copying tests between lab3 schedulers)

The lab3 template says of `student_load_state`, `student_service_state` and `student_queue_state`:
*"you may replace these fields"*. Their layout is each student's choice, so:

| Kind | Where | Portable? |
|---|---|---|
| **Contract tests**: only `scheduler_policy_*`, the observation/action structs and `student_queue_*` as opaque calls | `tests/common/` (`test_contract.cc`, `test_contract_behavior.cc`, `test_integration.cc`, ...) | **Yes**: run automatically on every lab3 scheduler, nothing to copy |
| **White-box tests**: read private fields (`demand`, `curr_run`, `cum_service`, `wake_credit`) or macros (`PERIOD`) | `scheduler/<name>/tests/test_load.cc`, `test_service.cc`, `test_queue.cc` | **No**: tied to one implementation; copying them fails to compile elsewhere |
| **Policy tests**: public API but encode one design (128 margin in placement, fair-share latency...) | `scheduler/<name>/tests/test_placement.cc`, `integration_behavior.cc` | Compile anywhere, but may *legitimately* fail on a different design |

Rule for `tests/common/`: never name a field of a `student_*_state` or a template-private macro.
A quick way to check: copy `scheduler/<name>/include` to a scratch scheduler, rename those fields
with `sed`, and run `tests/run.sh` on it: common tests must still compile and behave the same.

For a new lab3 scheduler (e.g. `lab3-nail`): do **not** copy the white-box files. `tests/run.sh lab3-nail`
already runs all of `tests/common/`. Add a white-box file there only by writing it against that
scheduler's own field names.

## Two kinds of testable scheduler

1. **Template-based** (like `lab3-idhibhat`): provides `include/scheduler_policy.h` (the adapter
   `scheduler_policy_*` + `student_queue_*`). `tests/common/` runs on it in addition to its own tests.
2. **Written directly in sched_ext** (like the planned `heracles`): no adapter, so `tests/common/`
   is skipped and only `scheduler/<name>/tests/*.cc` runs.

## Testing a scheduler written directly in sched_ext

A `.bpf.c` file cannot be linked into a gtest binary (it calls `scx_bpf_*` helpers and is checked by
the BPF verifier). Two layers instead:

- **Host tests (`unit_*` / `integration_*`)**: move every *decision* into a plain-C header with no
  BPF helpers (e.g. `scheduler/heracles/include/heracles_policy.h`: how many CPUs the LC partition
  needs given its demand and SLO slack, hysteresis, which CPU to give back, how to throttle the
  best-effort side). Both `scx_heracles.bpf.c` and the tests `#include` it, so the tested code is
  the code that runs. Keep the BPF file as thin glue (`scx_bpf_dsq_insert`, maps, timers).
  Tests may include it by name (`scheduler/<name>/` and `scheduler/<name>/include/` are on the
  include path).
- **Live tests (`live_*.cc`, `tests/run.sh <name> live`)**: attach the real scheduler in the VM, run
  workloads (e.g. memcached + a load generator vs. side loads) and assert on the measured SLO,
  throughput and work conservation. They call `REQUIRE_SCHED_EXT()` from `common/live_support.h`
  and are **skipped** without root or without `/sys/kernel/sched_ext`. `run.sh <name>` (= `all`)
  never runs them; libbpf is linked automatically if `pkg-config` finds it.

File naming in `scheduler/<name>/tests/`: `live_*.cc` -> `live_tests`, `integration_*.cc` ->
`integration_tests`, anything else -> `unit_tests`. Files are auto-globbed.

## Contract for template-based schedulers (enables `tests/common/`)

`scheduler/<name>/include/scheduler_policy.h` must provide, in host mode (`SCHEDULER_POLICY_BPF` undefined):
the types and `scheduler_policy_{init,runnable,quiescent,observe,load,running,stopping,select_cpu}`
from `lab3/policy_bridge.h`, plus `student_queue_{init,account,wake,position}` and
`scheduler_policy_vtime_before` used by the simulator.

## Status of the schedulers in this repo

- `lab3-idhibhat`: common + its own tests.
- `lab3-nail`: common + its own tests.
- `simple`: pure BPF, nothing host-testable (add a `tests/` only if you extract logic).
- `heracles`: empty. `run.sh heracles` starts working as soon as `scheduler/heracles/tests/` has a `.cc`.