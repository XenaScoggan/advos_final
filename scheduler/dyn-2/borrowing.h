/* SPDX-License-Identifier: GPL-2.0 */
/**
 * @file borrowing.h
 * @brief Step 4: idle memcached cores are lent to the side load, and taken back the moment
 *        memcached needs them.
 *
 * - Lend: a memcached core with nothing of its own to run (and no unclassified task)
 *   takes one side task from ::DSQ_SIDE, while the controller says memcached is comfortable
 *   (@c lend_ok). The borrower's slice is cut to ::borrow_slice_ns.
 * - Wake: a side task queued while no side core is idle wakes an idle memcached core to
 *   borrow it.
 * - Reclaim: a memcached task queued while no memcached core is idle preempts one
 *   borrower. That core is marked ::RUN_LEAVING so the next memcached task picks another
 *   borrower.
 *
 * Memcached never runs on a side core, as in dyn-1. With @c borrow_on == 0 this file does
 * nothing and dyn-2 partitions cores exactly like dyn-1.
 */
#ifndef DYN2_BORROWING_H
#define DYN2_BORROWING_H

#include "shared.h"
#include "controller.h"

/**
 * @brief Longest a borrower keeps a memcached core before it goes back to ::DSQ_SIDE, in ns
 *        (loader option @c -W; default 200 us).
 */
DYN2_RODATA volatile u64 borrow_slice_ns = 200000ULL;

/**
 * @brief Called when @p p starts running: record what its CPU runs now.
 *
 * A side task starting on a memcached core is a borrower: its slice is cut to
 * ::borrow_slice_ns and the borrow is counted in ::STAT_BORROW.
 *
 * @param[in,out] p     Task that starts running; its @c scx.slice may be shortened.
 * @param[in]     class The task's class.
 */
static __always_inline void borrow_note_running(struct task_struct *p, u32 class) {
  s32 cpu = scx_bpf_task_cpu(p);

  cpu_running_set(cpu, class);
  if (class == CLASS_SIDE && cpu_is_class(cpu, CLASS_SLO)) {
    if (p->scx.slice > borrow_slice_ns)
      p->scx.slice = borrow_slice_ns;
    stat_inc(STAT_BORROW);
  }
}

/**
 * @brief Called when @p p stops running: mark its CPU as ::RUN_IDLE in @c cpu_running.
 *
 * @param[in] p Task that stops running.
 */
static __always_inline void borrow_note_stopping(struct task_struct *p) {
  cpu_running_set(scx_bpf_task_cpu(p), RUN_IDLE);
}

/**
 * @brief Last step of dispatch on a memcached core: borrow one side task.
 *
 * @param[in] class Owner class of the dispatching CPU.
 * @return true if a side task was moved from ::DSQ_SIDE to the local queue; false if the CPU
 *         is not memcached's, borrowing is off, lending is not allowed this period, or
 *         ::DSQ_SIDE is empty.
 */
static __always_inline bool borrow_dispatch(u32 class) {
  if (class != CLASS_SLO || !borrow_on || !lend_ok)
    return false;
  return scx_bpf_dsq_move_to_local(DSQ_SIDE, 0);
}

/**
 * @brief Wake one idle memcached core so it borrows a waiting side task.
 *
 * Called when a side task is waiting and no side core is idle. The woken core borrows the task
 * in borrow_dispatch(). The first idle memcached core in CPU order is claimed and kicked.
 *
 * @return true if a core was kicked; false if borrowing is off, lending is not allowed this
 *         period, or no memcached core is idle.
 */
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

/**
 * @brief Get a core to a memcached task that was just queued on ::DSQ_SLO.
 *
 * An idle memcached core would never look at that queue by itself, so the first idle one in
 * CPU order is claimed and kicked. If none is idle and @p reclaim is set (and borrowing is
 * on), the first memcached core running a borrower is marked ::RUN_LEAVING and preempted, and
 * the preemption is counted in ::STAT_PREEMPT. A core already marked ::RUN_LEAVING is skipped,
 * so successive calls preempt different borrowers.
 *
 * @param[in] reclaim Whether a borrower may be preempted when no memcached core is idle.
 */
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

#endif /* DYN2_BORROWING_H */