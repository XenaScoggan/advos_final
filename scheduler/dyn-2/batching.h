/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Background OS jobs on a GAPBS core. A task pinned to one CPU (kworker,
 * ksoftirqd, and the rest) waits in that core's batch. GAPBS keeps the core
 * until the batch is due, then yields once so dispatch can run the queued
 * jobs. On a memcached core a pinned task stays on the local queue and runs
 * on the next slice.
 */
#ifndef DYN2_BATCHING_H
#define DYN2_BATCHING_H

#include "shared.h"

/* experiment.config.batch-background-jobs. Userspace sets both before load.
 * batch_on == 0 leaves a pinned task on the local queue. batch_ns is
 * cooldown-ms in nanoseconds; zero yields on the next enqueue. */
DYN2_RODATA volatile u32 batch_on = 1;
DYN2_RODATA volatile u64 batch_ns = 200000000ULL;

#define DSQ_KTHREAD_BASE 64

static __always_inline u64 kthread_dsq(u32 cpu) {
    return DSQ_KTHREAD_BASE + cpu;
}

/* Set when the side thread has yielded and dispatch still has to run the batch.
 * The timestamp in kthread_last is already updated, so the period check alone
 * would skip that run. */
DYN2_GLOBAL u32 batch_arm[MAX_CPUS];

/* The queue is nonempty and the last run was at least batch_ns ago. */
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

static __always_inline void batch_stamp(u32 cpu) {
  u64 *last = bpf_map_lookup_elem(&kthread_last, &cpu);

  if (last)
    *last = bpf_ktime_get_ns();
}

/* True when this side core has pinned kernel work older than one batch.
 * Records the run so the next check waits out the period, and arms dispatch. */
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

/* One dispatch queue of pinned tasks per CPU, created at attach. */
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

/* A pinned task on a GAPBS core waits in that core's batch and runs with
 * the others every batch_ns. On a memcached core it stays on the
 * local queue so it runs on the next slice. The thread that just ran on a
 * GAPBS core keeps that core, unless its batched kernel threads are due.
 * Then it goes to the shared queue so dispatch can run that batch first.
 * Returns true when this task was queued here. */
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

/* A side core runs its batch only when the period has elapsed, or the side
 * thread just yielded for it. At most eight jobs, one switch for the lot. */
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

#endif