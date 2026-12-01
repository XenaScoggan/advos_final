/* SPDX-License-Identifier: GPL-2.0 */
/**
 * @file batching.h
 * @brief Batching of background OS jobs on side-load (GAPBS) cores.
 *
 * A task pinned to one CPU (kworker, ksoftirqd, and the rest) waits in that core's batch.
 * GAPBS keeps the core until the batch is due, then yields once so dispatch can run the queued
 * jobs. On a memcached core a pinned task stays on the local queue and runs on the next slice.
 */
#ifndef DYN2_BATCHING_H
#define DYN2_BATCHING_H

#include "shared.h"

/**
 * @name Batching settings (experiment.config.batch-background-jobs)
 * Userspace sets both before load.
 * @{
 */
/** @brief Batching switch. 0 leaves a pinned task on the local queue. */
DYN2_RODATA volatile u32 batch_on = 1;
/** @brief Batch period: @c cooldown-ms in nanoseconds (default 200 ms). Zero yields on the
 *  next enqueue. */
DYN2_RODATA volatile u64 batch_ns = 200000000ULL;
/** @} */

/** @brief ID of the first per-CPU batch queue; CPU @c n uses DSQ_KTHREAD_BASE + @c n. */
#define DSQ_KTHREAD_BASE 64

/**
 * @brief Dispatch queue holding the batch of pinned tasks for one CPU.
 *
 * @param[in] cpu CPU whose batch queue to name.
 * @return The queue ID, ::DSQ_KTHREAD_BASE + @p cpu.
 */
static __always_inline u64 kthread_dsq(u32 cpu) {
    return DSQ_KTHREAD_BASE + cpu;
}

/**
 * @brief Per-CPU flag: the side thread has yielded and dispatch still has to run the batch.
 *
 * Needed because the timestamp in @c kthread_last is already updated by then, so the period
 * check alone would skip that run.
 */
DYN2_GLOBAL u32 batch_arm[MAX_CPUS];

/**
 * @brief Whether @p cpu's batch is due.
 *
 * @param[in] cpu CPU to check (must be below ::MAX_CPUS).
 * @return true if batching is on, the CPU's batch queue is nonempty, and the last run was at
 *         least ::batch_ns ago (or there has been no run yet, or ::batch_ns is 0).
 */
static __always_inline bool batch_period_elapsed(u32 cpu) {
  u64 *last, now, batch;

  if (!batch_on || scx_bpf_dsq_nr_queued(kthread_dsq(cpu)) <= 0)
    return false;
  last = bpf_map_lookup_elem(&kthread_last, &cpu);
  if (!last)
    return false;
  batch = batch_ns;
  now = bpf_ktime_get_ns();
  return !(*last && batch && now - *last < batch);
}

/**
 * @brief Record now as the time of @p cpu's last batch run, in @c kthread_last.
 *
 * @param[in] cpu CPU whose batch just ran (must be below ::MAX_CPUS).
 */
static __always_inline void batch_stamp(u32 cpu) {
  u64 *last = bpf_map_lookup_elem(&kthread_last, &cpu);

  if (last)
    *last = bpf_ktime_get_ns();
}

/**
 * @brief Whether this side core has pinned kernel work older than one batch.
 *
 * When it does, records the run so the next check waits out the period, and arms dispatch
 * through ::batch_arm.
 *
 * @param[in] cpu CPU to check.
 * @return true if the batch is due (and is now armed); false otherwise, including for a CPU
 *         outside [0, ::MAX_CPUS).
 */
static __always_inline bool side_kthreads_due(s32 cpu) {
  u32 key;

  if (cpu < 0 || cpu >= MAX_CPUS)
    return false;
  key = (u32)cpu;
  if (!batch_period_elapsed(key))
    return false;
  batch_stamp(key);
  batch_arm[key] = 1;
  return true;
}

/**
 * @brief Create one batch queue of pinned tasks per CPU, at attach.
 *
 * @return 0 on success, or the first error returned by scx_bpf_create_dsq().
 */
static __always_inline s32 batch_create_dsqs(void) {
  u32 cpu;
  s32 ret = 0;

  bpf_for(cpu, 0, MAX_CPUS) {
    ret = scx_bpf_create_dsq(DSQ_KTHREAD_BASE + cpu, -1);
    if (ret)
      return ret;
  }
  return 0;
}

/**
 * @brief Enqueue path for pinned tasks and for side threads that keep their core.
 *
 * - A task pinned to one CPU:
 *   - on a side (GAPBS) core with batching on, waits in that core's batch and runs with the
 *     others every ::batch_ns; an idle side core is kicked if the batch is already due;
 *   - otherwise (memcached core, or batching off), goes to that CPU's local queue so it runs on
 *     the next slice.
 * - A side thread that just ran on a side core (not a wake-up) keeps that core, unless its
 *   batched kernel threads are due; then it is left for the shared queue so dispatch can run
 *   that batch first.
 *
 * @param[in] p         Task being enqueued.
 * @param[in] class     The task's class.
 * @param[in] enq_flags Flags passed to ops.enqueue.
 * @return true if the task was queued here; false if the caller must queue it.
 */
static __always_inline bool batch_enqueue(struct task_struct *p, u32 class,
                                          u64 enq_flags) {
  s32 cpu = scx_bpf_task_cpu(p);

  if (p->nr_cpus_allowed == 1 && cpu >= 0 && cpu < MAX_CPUS) {
    if (batch_on && cpu_is_class(cpu, CLASS_SIDE)) {
      stat_inc(STAT_OTHER);
      scx_bpf_dsq_insert(p, kthread_dsq((u32)cpu), DYN_SLICE_NS, enq_flags);
      /* An idle side core has no slice to notice the batch. A busy one keeps
       * running until its own enqueue sees the period elapse. */
      if (batch_period_elapsed((u32)cpu))
        scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
      return true;
    }
    /* Batching off: this job runs on the next slice, one switch of its own. */
    if (cpu_is_class(cpu, CLASS_SIDE)) {
      stat_inc(STAT_BATCH_SWITCH);
      stat_inc(STAT_BATCH_JOB);
    }
    stat_inc(STAT_LOCAL);
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL_ON | (u32)cpu, DYN_SLICE_NS, enq_flags);
    return true;
  }
  if (class == CLASS_SIDE && !(enq_flags & SCX_ENQ_WAKEUP) &&
      cpu_is_class(cpu, CLASS_SIDE) && !side_kthreads_due(cpu)) {
    stat_inc(STAT_LOCAL);
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, DYN_SLICE_NS, enq_flags);
    return true;
  }
  return false;
}

/**
 * @brief Run a side core's batch from ops.dispatch, if it is due.
 *
 * Runs only when the period has elapsed or the side thread just yielded for it
 * (::batch_arm). Moves at most eight jobs to the local queue, counted as one switch for the
 * lot. Does nothing when batching is off, on a non-side core, or for a CPU outside
 * [0, ::MAX_CPUS).
 *
 * @param[in] cpu   CPU that is dispatching.
 * @param[in] class Owner class of @p cpu.
 */
static __always_inline void batch_dispatch(s32 cpu, u32 class) {
  u32 n, ran = 0, key;

  if (!batch_on || class != CLASS_SIDE || cpu < 0 || cpu >= MAX_CPUS)
    return;
  key = (u32)cpu;
  if (!batch_arm[key] && !batch_period_elapsed(key))
    return;
  if (!batch_arm[key])
    batch_stamp(key);
  batch_arm[key] = 0;
  bpf_for(n, 0, 8) {
    if (!scx_bpf_dsq_move_to_local(kthread_dsq(key), 0))
      break;
    if (!ran)
      stat_inc(STAT_BATCH_SWITCH);
    ran = 1;
    stat_inc(STAT_BATCH_JOB);
  }
}

#endif /* DYN2_BATCHING_H */