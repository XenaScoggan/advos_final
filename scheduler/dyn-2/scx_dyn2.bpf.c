/* SPDX-License-Identifier: GPL-2.0 */
/*
 * dyn-2. Two classes as in dyn-1: memcached (SLO) and the GAPBS / stress-ng side load, told apart by
 * comm; the first N online CPUs are memcached's (placement.h); pinned background jobs are batched on
 * side cores (batching.h). What differs:
 *
 *   step 3  N is decided in the kernel every millisecond, from memcached's own queueing delay and
 *           core utilisation (controller.h, include/dyn2_controller.h). The memtier p99 the loader
 *           forwards is only a safety net. There is no userspace controller.
 *   step 4  Idle memcached cores are lent to the side load with a short slice, and a waiting
 *           memcached task takes its core back by preempting the borrower (borrowing.h).
 *
 * Tasks are identified by comm, re-read on every runnable/running/stopping transition so an exec
 * from sudo/taskset/stdbuf, or a pthread rename from memcached to mc-worker, is noticed.
 */
#include "shared.h"
#include "batching.h"
#include "placement.h"
#include "controller.h"
#include "borrowing.h"

char _license[] SEC("license") = "GPL";

UEI_DEFINE(uei);

static __always_inline struct task_ctx *task_ctx(struct task_struct *p) {
  return bpf_task_storage_get(&task_ctx_stor, p, 0, 0);
}

static __always_inline bool comm_is(struct task_struct *p, const char *name) {
  return bpf_strncmp(p->comm, sizeof(p->comm), name) == 0;
}

/* The main thread keeps comm "memcached". Workers and helpers rename
 * themselves to mc-worker, mc-lrumaint, and the other mc-* names. */
static __always_inline bool is_memcached(struct task_struct *p) {
  return comm_is(p, "memcached") ||
         (p->comm[0] == 'm' && p->comm[1] == 'c' && p->comm[2] == '-');
}

static __always_inline u32 classify(struct task_struct *p) {
  if (is_memcached(p))
    return CLASS_SLO;
  if (comm_is(p, "pr") || comm_is(p, "pr_spmv") || comm_is(p, "bc") ||
      comm_is(p, "bfs") || comm_is(p, "cc") || comm_is(p, "cc_sv") ||
      comm_is(p, "sssp") || comm_is(p, "tc") || comm_is(p, "stress-ng") ||
      comm_is(p, "stress-ng-matri") || comm_is(p, "stress-ng-prime"))
    return CLASS_SIDE;
  return CLASS_OTHER;
}

static __always_inline u64 dsq_of(u32 class) {
  if (class == CLASS_SLO)
    return DSQ_SLO;
  if (class == CLASS_SIDE)
    return DSQ_SIDE;
  return DSQ_OTHER;
}

/* An idle side core never calls dispatch, so a task on the shared side queue
 * would sit there. Wake the lowest idle side core; it pulls that queue. With none idle, an idle
 * memcached core may borrow the task (borrowing.h). */
static __noinline void kick_idle_side(void) {
  const struct cpumask *idle;
  u32 cpu, nr = scx_bpf_nr_cpu_ids();
  bool kicked = false;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  idle = scx_bpf_get_idle_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    u32 key = cpu, *slot;

    if (cpu >= nr)
      break;
    if (!bpf_cpumask_test_cpu(cpu, idle))
      continue;
    slot = bpf_map_lookup_elem(&cpu_class, &key);
    if (!slot || *slot != CLASS_SIDE)
      continue;
    /* Claim it so the next queued task wakes a different idle core. */
    if (!scx_bpf_test_and_clear_cpu_idle(cpu))
      continue;
    // kick makes core run 1 dispatch cycle
    scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
    kicked = true;
    break;
  }
  scx_bpf_put_cpumask(idle);
  if (!kicked)
    borrow_wake_idle_slo();
}

static __always_inline void gauge_add(u32 class, int delta) {
  u32 *value = bpf_map_lookup_elem(&runnable, &class);

  if (value) // if not NULL (not failed to lookup)
    __sync_fetch_and_add(value, delta);
}

static __always_inline void recount(struct task_struct *p,
                                    struct task_ctx *task) {
  u32 next = classify(p);

  if (task->counted && next != task->class) {
    gauge_add(task->class, -1);
    gauge_add(next, 1);
  }
  task->class = next;
}

// chooses a CPU that already belongs to this task's class
static __noinline s32 pick_class_cpu(struct task_struct *p, s32 prev_cpu,
                                     u32 class, bool *is_idle) {
  const struct cpumask *idle;
  u32 cpu, nr = scx_bpf_nr_cpu_ids();
  s32 match = -1, idle_match = -1;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;

  idle = scx_bpf_get_idle_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    u32 key = cpu, *slot;

    if (cpu >= nr)
      break;

    // p->cpus_ptr is task's allowed set, so a CPU outside that set is skipped
    if (!bpf_cpumask_test_cpu(cpu, p->cpus_ptr))
      continue;

    slot = bpf_map_lookup_elem(&cpu_class, &key);
    // skip a CPU not labeled with this task's class, or failed to lookup
    if (!slot || *slot != class)
      continue;

    if (match < 0 || (s32)cpu == prev_cpu)
      match = cpu;

    // same choice, but only for idle CPUs
    if (bpf_cpumask_test_cpu(cpu, idle) &&
        (idle_match < 0 || (s32)cpu == prev_cpu))
      idle_match = cpu;
  }
  scx_bpf_put_cpumask(idle);

  // 1. return idle CPU of the right class
  // claims the idle CPU so two wakeups cannot both take it
  if (idle_match >= 0 && scx_bpf_test_and_clear_cpu_idle(idle_match)) {
    *is_idle = true;
    return idle_match;
  }

  // the claim fails, or there was no idle CPU of this class
  // 2. return busy CPU of the right class
  *is_idle = false;
  if (match >= 0)
    return match;

  // 3. return previous CPU if it's still allowed
  if (prev_cpu >= 0 && bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr))
    return prev_cpu;

  // prev_cpu can be different from scx_bpf_task_cpu(p) when the task is asleep
  // and the kernel wants the next wake to land somewhere else. An affinity
  // change, a CPU going offline, etc.

  // 4. return the task's current CPU where the task fell asleep
  return scx_bpf_task_cpu(p);
}

// Runs only on the wake path, after dyn_runnable, to pick a CPU.
// If that CPU is idle, the task is inserted straight onto that CPU's local
// queue and dyn_enqueue is skipped.
s32 BPF_STRUCT_OPS(dyn_select_cpu, struct task_struct *p, s32 prev_cpu,
                   u64 wake_flags) {
  struct task_ctx *task = task_ctx(p);
  u32 class = task ? task->class : classify(p);
  bool is_idle = false;
  s32 cpu;

  if (class == CLASS_OTHER) {
    // built-in picker
    cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
  } else {
    // Memcached and GAPBS here
    cpu = pick_class_cpu(p, prev_cpu, class, &is_idle);
  }

  if (is_idle) { // chosen cpu is idle, insert task into local queue
    stat_inc(STAT_LOCAL);
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, DYN_SLICE_NS, 0);
    // skips dyn_enqueue
  }
  return cpu;
}

// dyn_enqueue puts task on local/shared queue for its class,
// dyn_dispatch pulls it onto a core of that class later.

// Runs when the task still needs a queue: the wake target was busy, or a task
// that was already running gave up the CPU but is still runnable (slice
// expired, preempted, or yielded).
void BPF_STRUCT_OPS(dyn_enqueue, struct task_struct *p, u64 enq_flags) {
  struct task_ctx *task = task_ctx(p);
  u32 class = task ? task->class : classify(p);

  if (task)
    ctrl_note_waiting(task);
  if (batch_enqueue(p, class, enq_flags))
    return;

  stat_inc(class);
  scx_bpf_dsq_insert(p, dsq_of(class), DYN_SLICE_NS, enq_flags);
  if (class == CLASS_SIDE)
    kick_idle_side();
  /* A fresh wake-up, or a task pushed off a core that stopped being memcached's, should not wait
   * behind a borrower. A task whose slice just ended on its own memcached core runs there next. */
  else if (class == CLASS_SLO)
    slo_kick_for_queued((enq_flags & SCX_ENQ_WAKEUP) ||
                        !cpu_is_class(scx_bpf_task_cpu(p), CLASS_SLO));
}

// Runs when a CPU has finished its current task and its local queue is empty,
// so it needs the next one. It pulls from that core's own class queue, then
// from the other-class queue.
void BPF_STRUCT_OPS(dyn_dispatch, s32 cpu, struct task_struct *prev) {
  u32 key = cpu, *slot, class;
  u64 own;

  (void)prev;
  if (cpu < 0 || cpu >= MAX_CPUS)
    return;

  slot = bpf_map_lookup_elem(&cpu_class, &key);
  class = slot ? *slot : CLASS_SIDE;
  if (class == CLASS_SLO)
    own = DSQ_SLO;
  else if (class == CLASS_SIDE)
    own = DSQ_SIDE;
  else
    own = DSQ_OTHER;

  // A side core never runs memcached. A memcached core runs side tasks only as a borrower,
  // when it has nothing else to do (borrowing.h).

  batch_dispatch(cpu, class);

  // returns true when it moved a task onto this CPU
  // false when queue empty
  if (scx_bpf_dsq_move_to_local(own, 0))
    return;

  // A memcached or PageRank core then takes a task from DSQ_OTHER
  if (own != DSQ_OTHER && scx_bpf_dsq_move_to_local(DSQ_OTHER, 0))
    return;

  borrow_dispatch(class);
}

// runs just as the task begins executing on the CPU.
void BPF_STRUCT_OPS(dyn_running, struct task_struct *p) {
  struct task_ctx *task = task_ctx(p);

  if (!task)
    return;
  recount(p, task);
  ctrl_note_running(task);
  borrow_note_running(p, task->class);
}

// runs when it leaves the CPU.
// `runnable` == true if it will be queued again (preempted or out of slice)
// `runnable` == false if it is about to sleep.
void BPF_STRUCT_OPS(dyn_stopping, struct task_struct *p, bool runnable) {
  struct task_ctx *task = task_ctx(p);

  if (!task)
    return;
  recount(p, task);
  ctrl_note_stopping(task, runnable);
  borrow_note_stopping(p);
}

// Runs when a task becomes runnable, on a wake or a fresh fork,
// before it is placed on a queue.
// NOT called when running task is preempted (task never stops being runnable).
// Runnable count goes up; a memcached task starts waiting for a CPU.
void BPF_STRUCT_OPS(dyn_runnable, struct task_struct *p, u64 enq_flags) {
  struct task_ctx *task = task_ctx(p);

  (void)enq_flags;
  if (!task)
    return;

  task->class = classify(p);
  if (!task->counted) {
    gauge_add(task->class, 1);
    task->counted = true;
  }
  ctrl_note_waiting(task);
}

// Runs when a task stops being runnable: it blocks or exits.
// Runnable count goes down.
void BPF_STRUCT_OPS(dyn_quiescent, struct task_struct *p, u64 deq_flags) {
  struct task_ctx *task = task_ctx(p);

  (void)deq_flags;
  if (!task)
    return;
  recount(p, task);
  ctrl_note_quiescent(task);
  if (task->counted) {
    gauge_add(task->class, -1);
    task->counted = false;
  }
}

// runs when a task first comes under this scheduler:
// 1. every task that already exists at attach time
// 2. each new task as it is forked
s32 BPF_STRUCT_OPS(dyn_init_task, struct task_struct *p,
                   struct scx_init_task_args *args) {
  struct task_ctx *task;

  (void)args;
  task = bpf_task_storage_get(&task_ctx_stor, p, 0,
                              BPF_LOCAL_STORAGE_GET_F_CREATE);
  if (!task)
    return -ENOMEM;
  task->class = CLASS_OTHER;
  task->counted = false;
  task->enq_ts = 0;
  task->run_start = 0;
  return 0;
}

// runs when sched is attached
s32 BPF_STRUCT_OPS_SLEEPABLE(dyn_init) {
  s32 ret;

  if (scx_bpf_nr_cpu_ids() > MAX_CPUS)
    return -E2BIG;
  ret = scx_bpf_create_dsq(DSQ_SLO, -1);
  if (ret)
    return ret;
  ret = scx_bpf_create_dsq(DSQ_SIDE, -1);
  if (ret)
    return ret;
  ret = scx_bpf_create_dsq(DSQ_OTHER, -1);
  if (ret)
    return ret;
  ret = batch_create_dsqs();
  if (ret)
    return ret;
  ret = ctrl_init();
  if (ret)
    return ret;
  assign_cores(ASSIGN_FROM_INIT);
  return 0;
}

// runs when sched is detached
void BPF_STRUCT_OPS(dyn_exit, struct scx_exit_info *ei) { UEI_RECORD(uei, ei); }

SCX_OPS_DEFINE(dyn_ops, .select_cpu = (void *)dyn_select_cpu,
               .enqueue = (void *)dyn_enqueue, .dispatch = (void *)dyn_dispatch,
               .running = (void *)dyn_running, .stopping = (void *)dyn_stopping,
               .runnable = (void *)dyn_runnable,
               .quiescent = (void *)dyn_quiescent,
               .init_task = (void *)dyn_init_task, .init = (void *)dyn_init,
               .exit = (void *)dyn_exit, .name = "dyn2");