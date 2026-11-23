/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Background OS jobs on a GAPBS core. A task pinned to one CPU (kworker,
 * ksoftirqd, and the rest) waits in that core's batch. GAPBS keeps the core
 * until the batch is due, then yields once so dispatch can run the queued
 * jobs. On a memcached core a pinned task stays on the local queue and runs
 * on the next slice.
 */
#ifndef DYN1_BATCHING_H
#define DYN1_BATCHING_H

#include "shared.h"

/* experiment.config.batch-background-jobs. Userspace sets both before load.
 * batch_on == 0 leaves a pinned task on the local queue. batch_ns is
 * cooldown-ms in nanoseconds; zero yields on the next enqueue.
 * The host tests drop the const so a case can change the value. */
// const volatile globals, so the BPF compile puts them in the object's
// read-only section and records those names.
#ifndef DYN1_BATCH_MUTABLE
#define DYN1_BATCH_MUTABLE const
#endif
DYN1_BATCH_MUTABLE volatile u32 batch_on = 1;
DYN1_BATCH_MUTABLE volatile u64 batch_ns = 200000000ULL;

#define DSQ_KTHREAD_BASE 64

static __always_inline u64 kthread_dsq(u32 cpu) {
  return DSQ_KTHREAD_BASE + cpu;
}

/* True when this side core has pinned kernel work older than one batch. */
static __always_inline bool side_kthreads_due(s32 cpu) {
  u32 key = (u32)cpu;
  u64 *last, now, batch;

  if (!batch_on)
    return false;
  if (scx_bpf_dsq_nr_queued(kthread_dsq(key)) <= 0)
    return false;
  last = bpf_map_lookup_elem(&kthread_last, &key);
  if (!last)
    return false;
  batch = batch_ns;
  now = bpf_ktime_get_ns();
  if (*last && batch && now - *last < batch)
    return false;
  *last = now;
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
      return true;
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

/* A side core first runs the pinned kernel threads that came due. At most
 * eight, then the caller pulls the class queue. */
static __always_inline void batch_dispatch(s32 cpu, u32 class) {
  u32 n;

  if (!batch_on || class != CLASS_SIDE)
    return;
  bpf_for(n, 0, 8) {
    if (!scx_bpf_dsq_move_to_local(kthread_dsq((u32)cpu), 0))
      break;
  }
}

#endif
