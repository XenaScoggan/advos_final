/* SPDX-License-Identifier: GPL-2.0 */
/**
 * @file placement.h
 * @brief Which cores belong to memcached and which to the side load.
 *
 * The first @c slo_limit online CPUs are memcached's, as in dyn-1. Offline SMT siblings are
 * skipped and do not consume a slot. A core that changes owner is preempted.
 *
 * @par Differences from dyn-1
 * The limit comes from the in-kernel controller (controller.h), never from userspace, and
 * assign_cores() runs only when that limit changes (and at attach), not on every wake-up and
 * sleep.
 */
#ifndef DYN2_PLACEMENT_H
#define DYN2_PLACEMENT_H

#include "shared.h"

/**
 * @brief Minimum number of memcached cores (loader option @c -F).
 *
 * Zero does not raise the limit. Never applied above the number of online CPUs.
 */
DYN2_RODATA volatile u32 slo_floor = 1;

/**
 * @brief Label one CPU as memcached's (::CLASS_SLO) or the side load's (::CLASS_SIDE).
 *
 * An online CPU goes to memcached while fewer than @p want CPUs have been given to it in this
 * pass; every other CPU, including an offline one, goes to the side load. If the label
 * changes and the CPU is online, whatever runs there is preempted so the new owner gets the
 * core at once.
 *
 * @param[in]     cpu    CPU to label.
 * @param[in]     online Mask of online CPUs (from scx_bpf_get_online_cpumask()).
 * @param[in]     want   Number of CPUs memcached should own after this pass.
 * @param[in,out] given  Online CPUs already given to memcached in this pass; incremented when
 *                       @p cpu is given to memcached.
 */
static __noinline void assign_cpu(u32 cpu, const struct cpumask *online,
                                  u32 want, u32 *given) {
  u32 key = cpu, next, *slot;
  bool on = bpf_cpumask_test_cpu(cpu, online);

  slot = bpf_map_lookup_elem(&cpu_class, &key);
  if (!slot)
    return;

  if (on && *given < want) {
    next = CLASS_SLO;
    (*given)++;
  } else {
    next = CLASS_SIDE;
  }
  if (*slot == next)
    return;
  *slot = next;

  /* Preempt whatever runs there now so the core's new owner gets it at once. */
  if (on)
    scx_bpf_kick_cpu(cpu, SCX_KICK_PREEMPT);
}

/**
 * @brief Number of online CPUs this scheduler can use.
 *
 * @note No loop here on purpose: a counter carried through a @c bpf_for loop and compared
 *       afterwards stays precise, so the verifier cannot merge the loop's iterations and walks
 *       it thousands of times deep ("The sequence of 8193 jumps is too complex", -E2BIG at load).
 *
 * @return The number of online CPUs, at most ::MAX_CPUS.
 */
static __noinline u32 count_online(void) {
  const struct cpumask *online;
  u32 count;

  online = scx_bpf_get_online_cpumask();
  count = bpf_cpumask_weight(online);
  scx_bpf_put_cpumask(online);
  return count > MAX_CPUS ? MAX_CPUS : count;
}

/**
 * @name assign_cores() callers
 * Each caller has its own slot in ::assign_given: init and the timer callback may overlap for
 * the first period.
 * @{
 */
#define ASSIGN_FROM_INIT 0  /**< Called from the scheduler's init (at attach). */
#define ASSIGN_FROM_TIMER 1 /**< Called from the controller's timer callback. */
/** @} */

/**
 * @brief How many memcached cores assign_cores() has handed out so far, one slot per caller.
 *
 * Kept in @c .bss, not on the stack, for the same verifier reason as count_online(): a value
 * loaded from a map is not tracked across iterations, so the @c bpf_for loop in assign_cores()
 * converges at once.
 */
DYN2_GLOBAL u32 assign_given[2];

/**
 * @brief Relabel every CPU so the first @c slo_limit online CPUs are memcached's.
 *
 * The target is the value in @c slo_limit, raised to ::slo_floor and capped at the number of
 * online CPUs. A missing map gives memcached every online CPU. Each CPU below
 * min(nr_cpu_ids, ::MAX_CPUS) is then labelled by assign_cpu(), in CPU order.
 *
 * @param[in] from Caller, ::ASSIGN_FROM_INIT or ::ASSIGN_FROM_TIMER; selects the slot of
 *                 ::assign_given used as the pass's counter.
 */
static __noinline void assign_cores(u32 from) {
  const struct cpumask *online;
  u32 nr = scx_bpf_nr_cpu_ids();
  u32 online_nr, want, cpu, zero = 0, *limit, *given;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  online_nr = count_online();
  limit = bpf_map_lookup_elem(&slo_limit, &zero);
  want = !limit ? online_nr : *limit;
  if (slo_floor && want < slo_floor)
    want = slo_floor;
  if (want > online_nr)
    want = online_nr;

  given = &assign_given[from & 1];
  *given = 0;
  online = scx_bpf_get_online_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    assign_cpu(cpu, online, want, given);
  }
  scx_bpf_put_cpumask(online);
}

#endif