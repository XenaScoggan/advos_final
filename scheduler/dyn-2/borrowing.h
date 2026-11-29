/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Step 4: idle memcached cores are lent to the side load, and taken back the moment memcached
 * needs them.
 *
 *   lend     A memcached core with nothing of its own to run (and no unclassified task) takes one
 *            side task from DSQ_SIDE, while the controller says memcached is comfortable
 *            (lend_ok). The borrower's slice is cut to borrow_slice_ns.
 *   wake     A side task queued while no side core is idle wakes an idle memcached core to borrow.
 *   reclaim  A memcached task queued while no memcached core is idle preempts one borrower. That
 *            core is marked RUN_LEAVING so the next memcached task picks another borrower.
 *
 * Memcached never runs on a side core, as in dyn-1. With borrow_on == 0 this file does nothing
 * and dyn-2 partitions cores exactly like dyn-1.
 */
#ifndef DYN2_BORROWING_H
#define DYN2_BORROWING_H

#include "shared.h"
#include "controller.h"

/* Loader -W: longest a borrower keeps a memcached core before it goes back to DSQ_SIDE. */
DYN2_RODATA volatile u64 borrow_slice_ns = 200000ULL;

/* `p` starts running. Record what this CPU runs; a borrower gets the short slice. */
static __always_inline void borrow_note_running(struct task_struct *p, u32 class) {
  s32 cpu = scx_bpf_task_cpu(p);

  cpu_running_set(cpu, class);
  if (class == CLASS_SIDE && cpu_is_class(cpu, CLASS_SLO)) {
    if (p->scx.slice > borrow_slice_ns)
      p->scx.slice = borrow_slice_ns;
    stat_inc(STAT_BORROW);
  }
}

static __always_inline void borrow_note_stopping(struct task_struct *p) {
  cpu_running_set(scx_bpf_task_cpu(p), RUN_IDLE);
}

/* Last step of dispatch on a memcached core: borrow one side task. */
static __always_inline bool borrow_dispatch(u32 class) {
  if (class != CLASS_SLO || !borrow_on || !lend_ok)
    return false;
  return scx_bpf_dsq_move_to_local(DSQ_SIDE, 0);
}

/* A side task is waiting and no side core is idle: wake one idle memcached core, which will
 * borrow it in dispatch. Returns true when a core was kicked. */
static __noinline bool borrow_wake_idle_slo(void) {
  const struct cpumask *idle;
  u32 cpu, nr = scx_bpf_nr_cpu_ids();
  bool kicked = false;

  if (!borrow_on || !lend_ok)
    return false;
  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  idle = scx_bpf_get_idle_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    if (!cpu_is_class(cpu, CLASS_SLO) || !bpf_cpumask_test_cpu(cpu, idle))
      continue;
    if (!scx_bpf_test_and_clear_cpu_idle(cpu))
      continue;
    scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
    kicked = true;
    break;
  }
  scx_bpf_put_cpumask(idle);
  return kicked;
}

/* A memcached task was queued on DSQ_SLO. An idle memcached core would never look at that
 * queue by itself, so wake one. If none is idle and `reclaim`, preempt one borrower instead. */
static __noinline void slo_kick_for_queued(bool reclaim) {
  const struct cpumask *idle;
  u32 cpu, nr = scx_bpf_nr_cpu_ids();
  bool done = false;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  idle = scx_bpf_get_idle_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    if (!cpu_is_class(cpu, CLASS_SLO) || !bpf_cpumask_test_cpu(cpu, idle))
      continue;
    if (!scx_bpf_test_and_clear_cpu_idle(cpu))
      continue;
    scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
    done = true;
    break;
  }
  scx_bpf_put_cpumask(idle);
  if (done || !reclaim || !borrow_on)
    return;

  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    if (!cpu_is_class(cpu, CLASS_SLO) || cpu_running_get(cpu) != CLASS_SIDE)
      continue;
    cpu_running_set(cpu, RUN_LEAVING);
    scx_bpf_kick_cpu(cpu, SCX_KICK_PREEMPT);
    stat_inc(STAT_PREEMPT);
    break;
  }
}

#endif