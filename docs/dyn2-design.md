# dyn-2 design

This document explains **why** dyn-2 is built the way it is. For **what** it does (option, report line, files) see [`scheduler/dyn-2/README.md`](../scheduler/dyn-2/README.md). For the code itself, see the Doxygen comments in `scheduler/dyn-2/`.

![dyn-2](./imgs/dyn-2.png)

## 1. Problem and goals

Two workloads share the cores under test:
- **memcached**, latency-critical, with a p99 SLO;
- a **side load** (GAPS PageRank and friends, or stress-ng `prime` / `matrixprod`), best effort, which competes for CPU, and memory bandwidth.

The project asks a scheduler to support these claims:

| Claim | What it means for the design |
| --- | --- |
| **1. SLO protection** | At peak load, memcached must have enough CPU, quickly enough, that p99 stays under the SLO. |
| **2. Better utilisation** | Below peak, the side load must get the capacity memcached does not need. |
| **3. Dynamic adaptation** | When demand changes, the split must follow fast, without oscillating or leaving cores idle. |

The rule of the game is that the resource under test is equal across experiments: every scheduler gets the same cores. dyn-2 only changes **how they are shared**.

## 2. The design space

| Scheduler | How cores are shared | Signal | Reaction time | Weakness against the claims |
| --- | --- | --- | --- | --- |
| `linux` (EEVDF) | Everyone shares every core, fair share by weight | none | - | No notion of SLO. The side load preempts memcached and pollutes its caches, so claim 1 fails at load. |
| `linux-static` (EEVDF + taskset) | Fixed split, chosen before the run | none | never | Must be sized for peak (wastes cores below it, claim 2) or for average (violates the SLO at peak, claim 1). Cannot adapt (claim 3). |
| `custom_static` | Fixed split in sched_ext, by cgroup | none | never | Same trade-off as `linux-static` with a sched_ext implementation. |
| **dyn-1** | Whole cores move between the two classes | memtier p99, 1s windows, decided in userspace | seconds | Reacts only after latency has already risen. Idle memcached cores stay idle. |
| **heracles** | Core and resource allocation by a feedback controller | tail-latency slack | seconds | Same latency-driven loop as dyn-1. Its strength, partitioning caches and memory bandwidth too, needs hardware support (Intel CAT/MBA) that sched_ext alone does not give. |
| **dyn-2** | Whole cores, decided in the kernel; idle memcached cores are lent out. | memcached's queueing delay and utilisation, measured in BPF; p99 as a safety net | ~1 ms | See §5 (limits). |

Research systems that shaped dyn-2:

- **Heracles** (Lo et al., ISCA 2015): a controller that grows or shrinks best-effort work from the latency-critical job's tail-latency slack, at second timescales. dyn-1 and our heracles are in this family.
- Similar to dyn-1, but reacts to queueing delay instead of latency measured.
- **Arachne** (Qin et al., OSDI 2018): grants whole cores to applications based on their utilisation. That's the second half of dyn-2's signal.

## 3. Overview

dyn-2 keeps dyn-1's mechanisms and changes two policies:

1. **Same as dyn-1**: tasks are classified by `comm` into memcached (SLO), side, and other. Each class has its own queue. The first N online CPUs belong to memcached and the rest to the side load. Pinned kernel threads are batched on side cores.
2. **Step 3, the controller**: N is decided **in the kernel, every 1 ms**, from memcached's **queueing delay** and **core utilisation**. memtier's p99 is only a safety net.
3. **Step 4, borrowing**: an idle memcached core may run a side task with a short slice. A memcached task that has to wait takes the core back by preemption.

## 4. Decisions and rationale

Each decision lists the choice, why, the alternatives that were rejected, and the cost.

### D1. Implement it as a sched_ext BPF scheduler

- **Why:** a scheduler sees every wake-up, enqueue and context switch, which is exactly where queueing delay is measured and where a core can be handed over. sched_ext gives that position without patching or rebooting the kernel, and a buggy scheduler is unloaded automatically instead of crashing the machine.
- **Rejected:** cpusets/taskset changed from userspace(what dyn-1's actions boil down to): an update costs a syscall and task migrations, and userspace sees no per-task events. A userspace agent such as Google's ghOSt: adds a round trip per decision.
- **Cost:** the BPF verifier constrains the code (see D12), and the scheduler only runs on kernels with `CONFIG_SCHED_CLASS_EXT`.

### D2. Classify tasks by `comm`, re-read on every transition

- **Why:** the runner starts both workloads with `taskset` and no separate cgroups, so the command name is the information available. Re-reading it on `runnable`, `running`, `stopping` and `quiescent` catches an exec (`sudo` → `taskset` → `memcached`) and memcached's worker threads renaming themselves to `mc-*`.
- **Rejected:** cgroups (what `custom_static` and heracles use). Cleaner, but they need the runner to set up and populate groups for every workload.
- **Cost:** fragile if a workload changes its thread names. The list lives in one function (`classify()`) to keep that manageable.

## D3. Partition whole cores instead of time-sharing them

- **Why:** when memcached and PageRank alternate on a core, every switch pollutes memcached's L1/L2 and adds a wake-up delay that shows up directly in the tail. Giving each class its own cores (`linux-static`'s insight) removes both. dyn-2 keeps the split and makes it move.
- **Rejected:** weights or priorities on shared cores (EEVDF's approach). A higher weight still shares the core, so the side load still preempts memcached and pollutes its caches.
- **Cost:** a core dedicated to memcached is wasted when memcached is idle. Borrowing (D9) exists to recover that.

### D4. Memcached owns the *first N online* CPUs

- **Why:** a deterministic, contiguous set makes N the controller's only state. A change of N relabels only the CPUs at the boundary, and the plots can show "which CPUs" from N alone. Offline SMT siblings are skipped so a hidden sibling never counts as one of memcached's cores.
- **Rejected:** choosing CPUs by load or cache locality. More state, more relabelling, and harder to reason about.
- **Cost:** no topology awareness: no choice of sockets, LLC domains or SMT pairing.

### D5. Drive the controller with queueing delay and utilisation, not p99

- **Why:** p99 is a **lagging** signal. memtier reports it once per window (1 s), after requests have already been slow, and it is measured on another machine. **Queueing delay**, the time a runnable memcached thread waits for a CPU, rises **the moment memcached is short of cores**, before the tail moves, and the scheduler measures it locally on every context switch. **Utilisation** catches the case where memcached is saturated but not queueing yet, for example with few but busy threads (Arachne's signal).
- **Rejected:** p99 alone (dyn-1, Heracles): too slow for the claim 3 time-series experiment. Request rate: not visible to the scheduler.
- **Cost:** queueing delay only covers **CPU** waiting. Latency added by memory-bandwidth or cache contention (the PageRank case) does not show up there. That is why p99 stays as a safety net (D7).

### D6. Run the controller in the kernel, every 1 ms (`bpf_timer`)

- **Why:** claim 3 is about reaction time. A `bpf_timer` callback reads the period's sums and relabels cores without leaving the kernel, so the loop is 1 ms instead of dyn-1's 1 s signal plus 100 ms userspace poll. The loader is left with I/O only: forwarding the p99 file and writing the report.
- **Rejected:** a faster userpace loop. It still pays a syscall per map read and per decision, and gains nothing because the signal is already in the kernel. Deciding on every scheduling event: too noisy and too costly in hot paths.
- **Cost:** a 1 ms average is noisy at low load, which the hysteresis in D7 compensates for. The timer adds one small callback per millisecond.

### D7. An asymmetric controller with hysteresis and a p99 guard

| Rule | Value | Rationale |
| --- | --- | --- |
| **Grow fast** | delay > 50 µs or util > 80 % → +1 core per 50 µs of delay (at least 1), immediately | An SLO violation costs more than a briefly over-provisioned memcached. Growing in proportion to the delay closes a large gap in one step rather than one core per period. |
| **Shrink slowly** | delay < 10 µs **and** util < 40 % for 50 periods (50 ms) → −1 core | Load is bursty. Giving a core back on one quiet millisecond would oscillate. One core at a time limits the damage of a wrong decision. |
| **Hysteresis band** | between the two thresholds: hold, reset the calm count | Two thresholds (50 µs / 10 µs, 80 % / 40 %) prevent flip-flopping around a single set point. |
| **p99 guard** | p99 ≥ SLO → every core; p99 ≥ 80 % of the SLO → never shrink | The delay signal misses non-CPU interference (D5). The real SLO still decides at the extremes. |
| **Bounds** | floor ≤ N ≤ min(`-c`, online CPUs) | The floor (a quarter of the test set from the runner) keeps memcached responsive when the first burst arrives. The cap respects the "equal resources" rule. |

This is the classic "additive increase, slow decrease" shape of congestion control, inverted: here the resource is **added** and **released** slowly.

- **Rejected:** a PID controller. It needs tuning for each workload and has no natural place for the SLO guard. A symmetric controller oscillates under bursty load.
- **Cost:** the thresholds are starting points, not measured optima (see §6).

### D8. Keep p99 as a two-level safety net

- **Why:** see D5 and D7. It covers memory-bandwidth and cache interference, which CPU scheduling cannot see, and any case where the delay signal underestimates the problem.
- **Cost:** the safety net acts on a 1 s signal, so it only catches slow problems.

### D9. Lend idle memcached cores, reclaim them by preemption

- **Why:** this is claim 2. Static partitions and dyn-1 leave memcached's cores idle between bursts. dyn-2 lets an idle memcached core take one side task, under these rules:
    - **Only when memcached is comfortable** (`lend_ok`: delay, utilisation and p99 all below their high marks). Under pressure, the cores stay free for memcached's next wake-up instead of being preempted back from a borrower.
    - **With a short slice** (200 µs instead of 1 ms), so a borrower gives the core back quickly even without preemption.
    - **Reclaimed by preemption** (`SCX_KICK_PREEMPT`) as soon as a memcached task has to wait and no memcached core is idle. The preempted core is marked `RUN_LEAVING` so the next waiting task picks a different borrower instead of preempting the same one twice.
- **Rejected:** letting the side load run on memcached cores at all times (EEVDF), which loses SLO protection. Lending only via N (shrinking faster), which is too slow to fill gaps of a few milliseconds.
- **Cost:** a borrower pollutes the caches of the core memcached will come back to, and a reclaim costs a preemption plus a context switch on memcached's critical path. The `no-borrowing` and `long-borrowing-slice` ablation measure this.

### D10. Batch pinned kernel threads on side cores (inherited from dyn-1)

- **Why:** per-CPU kernel threads (kworker, ksoftirqd, …) interrupt the side load many times per second, and each interruption costs a context switch and cache disruption. On side cores they wait in a per-CPU batch run every 200 ms, so the side load is interrupted once per batch. On memcached cores they run on the next slice, because memcached's own I/O may depend on them.
- **Cost:** kernel work on side cores is delayed by up to the batch period.

### D11. Put all the policy in a pure header, tested on the host

- **Why:** every number and decision of the controller is in `include/dyn2_controller.h`: plain C with no BPF helpers. included both by the BPF program and by the GoogleTest suite. The tested code is the code that runs. The BPF glue is also tested on the host against fakes of the sched_ext and BPF interfaces.
- **Cost:** the fakes must follow the kernel's behaviour. Live tests in the VM cover what they cannot.

### D12. Choices forced by the BPF verifier and BPF

- **Mutable globals are not `static` in the BPF build (`DYN2_GLOBAL`).** clang splits a static struct global into per-field variables but still writes the whole struct type into the `.bss` BTF, and the kernel rejects that BTF.
- **No loop-carried counters compared after the loop.** `count_online()` uses `bpf_cpumask_weight()`, and `assign_cores()` keeps its counter in `.bss`. Otherwise the verifier cannot merge loop iterations and fails with "The sequence of 8193 jumps is too complex" (`-E2BIG`).
- **The skeleton embeds `ctrl` and `ctrl_cfg`,** so the loader includes `dyn2_controller.h`. The map value types shared with the loader are in `include/dyn2_abi.h`.

## 5. Limits and what dyn-2 does not do

- **No cache or memory-bandwidth partitioning.** A CPU scheduler cannot directly limit how much bandwidth PageRank uses. dyn-2 relies on the p99 guard to give memcached more cores when interference hurts. Throttling the side load on memory-bandwidth contention (a third step, using perf counters) was considered and dropped for time.
- **Queueing delay is CPU-only**, and memcached's request latency also includes the network stack and interference, so the signal is a proxy, not the SLO.
- **One latency-critical workload.** Several (PARTIES-style) would need one controller per workload and arbitration between them.
- **No topology awareness** (D4) and at most 64 CPUs (`MAX_CPUS`).
- **`comm` classification** (D2) depends on the workloads' thread names.

## 6. How to evaluate the decisions

The suite `experiments/slo-suite/config/dyn-2_ablation.yaml` runs one configuration per decision:

| Config (`experiments/slo-aware/config/dyn-2-ablation/`) | Change from `full_dyn-2` | Tests decision |
| --- | --- | --- |
| `full_dyn-2.yaml` | none (reference) | - |
| `no-borrowing.yaml` | borrowing off (dyn-1-style partitioning with the new controller) | D9: does lending raise side-load throughput, and at what p99 cost? |
| `long-borrowing-slice.yaml` | borrow slice 1000 µs instead of 200 µs | D9: is the short slice needed? |
| `slow-shrink.yaml` | calm time 500 ms instead of 50 ms | D7: shrink speed vs. idle capacity |
| `delay-high-100us.yaml` | grow threshold 100 µs instead of 50 µs | D5/D7: sensitivity of the grow trigger |
| `prime-sideload.yaml` | CPU-bound side load instead of PageRank | D5/D8: behaviour without memory-bandwidth interference |

`dyn_1_vs_dyn_2_9.yaml` compares dyn-2 with dyn-1 directly. To support the three claims, read each run's p99 against offered load (claim 1), side-load throughput below peak (claim 2), and the CPU time series under a load step (claim 3).

## References

- D. Lo, L. Cheng, R. Govindaraju, P. Ranganathan, C. Kozyrakis. *Heracles: Improving Resource Efficiency at Scale.* ISCA 2015.
- A. Ousterhout, J. Fried, J. Behrens, A. Belay, H. Balakrishnan. *Shenango: Achieving High CPU Efficiency for Latency-sensitive Datacenter Workloads.* NSDI 2019.
- J. Fried, Z. Ruan, A. Ousterhout, A. Belay. *Caladan: Mitigating Interference at Microsecond Timescales.* OSDI 2020.
- H. Qin, Q. Li, J. Speiser, P. Kraft, J. Ousterhout. *Arachne: Core-Aware Thread Management.* OSDI 2018.
- S. Chen, C. Delimitrou, J. F. Martínez. *PARTIES: QoS-Aware Resource Partitioning for Multiple Interactive Services.* ASPLOS 2019.
- J. T. Humphries et al. *ghOSt: Fast & Flexible User-Space Delegation of Linux Scheduling.* SOSP 2021.
- Linux kernel documentation, *Extensible Scheduler Class* (`Documentation/scheduler/sched-ext.rst`).
