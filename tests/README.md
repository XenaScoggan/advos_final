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

## Contract for a host-testable scheduler

`scheduler/<name>/include/scheduler_policy.h` must provide, in host mode (`SCHEDULER_POLICY_BPF` undefined):
the types and `scheduler_policy_{init,runnable,quiescent,observe,load,running,stopping,select_cpu}`
from `lab3/policy_bridge.h`, plus `student_queue_{init,account,wake,position}` and
`scheduler_policy_vtime_before` used by the simulator. A scheduler derived from the lab 3 template
satisfies this as is.

## Status of the schedulers in this repo

- `lab3-idhibhat`: testable (common + its own unit tests).
- `simple`: pure BPF (`scx_simple.bpf.c` talks to `scx_bpf_*` directly), no policy header, so it is
  rejected with an explicit message. Testing it requires the live VM harness, or extracting its logic
  into a header.
- `heracles`: empty for now; as soon as it gets an `include/scheduler_policy.h`, `run.sh heracles`
  works with no change to the tests.