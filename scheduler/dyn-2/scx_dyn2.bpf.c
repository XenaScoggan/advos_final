/* SPDX-License-Identifier: GPL-2.0 */
/**
 * @file scx_dyn2.bpf.c
 * @brief dyn-2 sched_ext scheduler: the BPF struct_ops callbacks.
 *
 * Two classes as in dyn-1: memcached (SLO) and the GAPBS / stress-ng side load, told apart by
 * comm. The first N online CPUs are memcached's (placement.h), and pinned background jobs are
 * batched on side cores (batching.h).
 *
 * @par What differs from dyn-1
 * - Step 3: N is decided in the kernel every millisecond, from memcached's own queueing
 *   delay and core utilisation (controller.h, include/dyn2_controller.h). The memtier p99 the
 *   loader forwards is only a safety net. There is no userspace controller.
 * - Step 4: idle memcached cores are lent to the side load with a short slice, and a
 *   waiting memcached task takes its core back by preempting the borrower (borrowing.h).
 *
 * Tasks are identified by comm, re-read on every runnable/running/stopping transition so an
 * exec from sudo/taskset/stdbuf, or a pthread rename from memcached to mc-worker, is noticed.
 */
#include "shared.h"
#include "batching.h"
#include "placement.h"
#include "controller.h"
#include "borrowing.h"

/** @brief License of the BPF object; GPL is required for the sched_ext kfuncs. */
char _license[] SEC("license") = "GPL";

/** @brief User exit info: why the scheduler was unloaded, reported to the loader. */
UEI_DEFINE(uei);

/**
 * @brief Look up @p p's ::task_ctx (without creating it).
 *
 * @param[in] p Task to look up.
 * @return The task's context, or NULL if it has none (it was never passed to dyn_init_task()).
 */
static __always_inline struct task_ctx *task_ctx(struct task_struct *p) {
  return bpf_task_storage_get(&task_ctx_stor, p, 0, 0);
}

/**
 * @brief Whether @p p's comm is exactly @p name.
 *
 * @param[in] p    Task to check.
 * @param[in] name Name to compare against (a constant string).
 * @return true on an exact match.
 */
static __always_inline bool comm_is(struct task_struct *p, const char *name) {
  return bpf_strncmp(p->comm, sizeof(p->comm), name) == 0;
}

/**
 * @brief Whether @p p is a memcached thread.
 *
 * The main thread keeps comm "memcached". Workers and helpers rename themselves to mc-worker,
 * mc-lrumaint, and the other mc-* names.
 *
 * @param[in] p Task to check.
 * @return true if the comm is "memcached" or starts with "mc-".
 */
static __always_inline bool is_memcached(struct task_struct *p) {
  return comm_is(p, "memcached") ||
         (p->comm[0] == 'm' && p->comm[1] == 'c' && p->comm[2] == '-');
}

/**
 * @brief Class of @p p, from its comm.
 *
 * @param[in] p Task to classify.
 * @return ::CLASS_SLO for memcached threads; ::CLASS_SIDE for the GAPBS kernels (pr, pr_spmv,
 *         bc, bfs, cc, cc_sv, sssp, tc) and stress-ng (including its truncated worker names);
 *         ::CLASS_OTHER for everything else.
 */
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

/**
 * @brief Shared dispatch queue of a class.
 *
 * @param[in] class A class.
 * @return ::DSQ_SLO, ::DSQ_SIDE, or ::DSQ_OTHER for anything else.
 */
static __always_inline u64 dsq_of(u32 class) {
  if (class == CLASS_SLO)
    return DSQ_SLO;
  if (class == CLASS_SIDE)
    return DSQ_SIDE;
  return DSQ_OTHER;
}

/**
 * @brief Wake a core to run a side task just queued on ::DSQ_SIDE.
 *
 * An idle side core never calls dispatch, so a task on the shared side queue would sit there.
 * Wake the lowest idle side core; it pulls that queue. With none idle, an idle memcached core
 * may borrow the task (borrow_wake_idle_slo()).
 */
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

/**
 * @brief Atomically add @p delta to @p class's entry in the @c runnable map.
 *
 * @param[in] class Class whose runnable count changes.
 * @param[in] delta +1 or -1.
 */
static __always_inline void gauge_add(u32 class, int delta) {
  u32 *value = bpf_map_lookup_elem(&runnable, &class);

  if (value) // if not NULL (not failed to lookup)
    __sync_fetch_and_add(value, delta);
}

/**
 * @brief Re-classify @p p, moving its runnable count if its class changed.
 *
 * Catches an exec or a thread rename since the last transition. The @c runnable counts move
 * only if the task is currently counted.
 *
 * @param[in]     p    Task to re-classify.
 * @param[in,out] task Its context; task_ctx::class is updated.
 */
static __always_inline void recount(struct task_struct *p,
                                    struct task_ctx *task) {
  u32 next = classify(p);

  if (task->counted && next != task->class) {
    gauge_add(task->class, -1);
    gauge_add(next, 1);
  }
  task->class = next;
}

/**
 * @brief Choose a CPU that already belongs to @p p's class.
 *
 * Among the CPUs @p p may run on and that are labelled @p class, in order of preference:
 * 
 * 1. an idle one, @p prev_cpu if it qualifies, otherwise the lowest (claimed so two wake-ups
 *    cannot both take it);
 * 
 * 2. a busy one, with the same tie-break;
 * 
 * 3. @p prev_cpu, if the task may still run there;
 * 
 * 4. the task's current CPU.
 *
 * @param[in]  p        Task being woken.
 * @param[in]  prev_cpu CPU the kernel suggests (where the task last ran).
 * @param[in]  class    The task's class.
 * @param[out] is_idle  Set to true if the returned CPU was idle and has been claimed.
 * @return The chosen CPU.
 */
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

/**
 * @brief ops.select_cpu: pick a CPU for a waking task.
 *
 * Runs only on the wake path, after dyn_runnable(). ::CLASS_OTHER tasks use the built-in
 * picker; memcached and side tasks use pick_class_cpu(). If the chosen CPU is idle, the task is
 * inserted straight onto that CPU's local queue and dyn_enqueue() is skipped.
 *
 * @param[in] p          Waking task.
 * @param[in] prev_cpu   CPU the task last ran on.
 * @param[in] wake_flags Wake-up flags (@c SCX_WAKE_*).
 * @return The CPU the task should be woken on.
 */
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

/**
 * @brief ops.enqueue: queue a task that still needs a CPU.
 *
 * Runs when the wake target was busy, or when a running task gave up the CPU but is still
 * runnable (slice expired, preempted, or yielded). dyn_dispatch() later pulls the task onto a
 * core of its class.
 *
 * - Pinned tasks, and side threads keeping their core, are handled by batch_enqueue().
 * - Everything else goes to its class's shared queue. A side task then wakes an idle core
 *   (kick_idle_side()). A memcached task wakes an idle memcached core, and may preempt a
 *   borrower if it is a fresh wake-up or was pushed off a core that stopped being memcached's
 *   (slo_kick_for_queued()).
 *
 * @param[in] p         Task to queue.
 * @param[in] enq_flags Enqueue flags (@c SCX_ENQ_*).
 */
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

/**
 * @brief ops.dispatch: give a CPU its next task.
 *
 * Runs when a CPU has finished its current task and its local queue is empty. In order: run
 * the side core's batch if due (batch_dispatch()), pull from the core's own class queue, then
 * from ::DSQ_OTHER, and finally, on a memcached core, borrow a side task (borrow_dispatch()).
 * A CPU missing from @c cpu_class is treated as a side core.
 *
 * @param[in] cpu  CPU that needs a task.
 * @param[in] prev Task that just ran on @p cpu (unused).
 */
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

/**
 * @brief ops.running: a task begins executing on its CPU.
 *
 * Re-classifies the task, ends a memcached task's wait and starts its busy time
 * (ctrl_note_running()), and records what the CPU runs, cutting a borrower's slice
 * (borrow_note_running()).
 *
 * @param[in] p Task that starts running.
 */
void BPF_STRUCT_OPS(dyn_running, struct task_struct *p) {
  struct task_ctx *task = task_ctx(p);

  if (!task)
    return;
  recount(p, task);
  ctrl_note_running(task);
  borrow_note_running(p, task->class);
}

/**
 * @brief ops.stopping: a task leaves its CPU.
 *
 * Re-classifies the task, adds a memcached task's busy time (and starts a new wait if it stays
 * runnable) with ctrl_note_stopping(), and marks the CPU idle in @c cpu_running.
 *
 * @param[in] p        Task that stops running.
 * @param[in] runnable true if it will be queued again (preempted or out of slice); false if it
 *                     is about to sleep.
 */
void BPF_STRUCT_OPS(dyn_stopping, struct task_struct *p, bool runnable) {
  struct task_ctx *task = task_ctx(p);

  if (!task)
    return;
  recount(p, task);
  ctrl_note_stopping(task, runnable);
  borrow_note_stopping(p);
}

/**
 * @brief ops.runnable: a task becomes runnable, on a wake or a fresh fork.
 *
 * Runs before the task is placed on a queue. Not called when a running task is preempted (it
 * never stops being runnable). Classifies the task, counts it in @c runnable, and starts a
 * memcached task's wait.
 *
 * @param[in] p         Task that became runnable.
 * @param[in] enq_flags Enqueue flags (unused).
 */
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

/**
 * @brief ops.quiescent: a task stops being runnable (it blocks or exits).
 *
 * Re-classifies the task, clears its wait timestamp, and removes it from the @c runnable
 * count.
 *
 * @param[in] p         Task that stopped being runnable.
 * @param[in] deq_flags Dequeue flags (unused).
 */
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

/**
 * @brief ops.init_task: a task first comes under this scheduler.
 *
 * Called for every task that already exists at attach time, and for each new task as it is
 * forked. Creates its ::task_ctx with class ::CLASS_OTHER, not counted, and no timestamps.
 *
 * @param[in] p    The task.
 * @param[in] args Init arguments (unused).
 * @return 0 on success, -ENOMEM if the task storage could not be created.
 */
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

/**
 * @brief ops.init: the scheduler is being attached.
 *
 * Creates the class queues and the per-CPU batch queues, starts the controller (ctrl_init()),
 * and labels the cores (assign_cores()).
 *
 * @return 0 on success; -E2BIG if the machine has more than ::MAX_CPUS CPU IDs; otherwise the
 *         first error from creating a queue or starting the controller.
 */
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

/**
 * @brief ops.exit: the scheduler is detached; records why in ::uei for the loader.
 *
 * @param[in] ei Exit information from the kernel.
 */
void BPF_STRUCT_OPS(dyn_exit, struct scx_exit_info *ei) { UEI_RECORD(uei, ei); }

/** @brief The struct_ops table registering dyn-2's callbacks with sched_ext, as "dyn2". */
SCX_OPS_DEFINE(dyn_ops, .select_cpu = (void *)dyn_select_cpu,
               .enqueue = (void *)dyn_enqueue, .dispatch = (void *)dyn_dispatch,
               .running = (void *)dyn_running, .stopping = (void *)dyn_stopping,
               .runnable = (void *)dyn_runnable,
               .quiescent = (void *)dyn_quiescent,
               .init_task = (void *)dyn_init_task, .init = (void *)dyn_init,
               .exit = (void *)dyn_exit, .name = "dyn2");