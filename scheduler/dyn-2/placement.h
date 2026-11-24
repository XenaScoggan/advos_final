/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Which cores belong to memcached: the first `slo_limit` online CPUs, as in dyn-1. Offline SMT
 * siblings are skipped and do not consume a slot. A core that changes owner is preempted.
 *
 * Differences from dyn-1: the limit comes from the in-kernel controller (controller.h), never
 * from userspace, and assign_cores() runs only when that limit changes (and at attach), not on
 * every wake-up and sleep.
 */
#ifndef DYN2_PLACEMENT_H
#define DYN2_PLACEMENT_H

#include "shared.h"

/* Minimum memcached cores (loader -F). Zero does not raise the limit. */
DYN2_RODATA volatile u32 slo_floor = 1;

/* Labels one CPU as memcached's (CLASS_SLO) or the side load's (CLASS_SIDE).
 * `given` counts the online CPUs already given to memcached in this pass. */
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

/* Online CPUs this scheduler can use (at most MAX_CPUS). */
static __noinline u32 count_online(void) {
  const struct cpumask *online;
  u32 nr = scx_bpf_nr_cpu_ids(), cpu, count = 0;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  online = scx_bpf_get_online_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    if (bpf_cpumask_test_cpu(cpu, online))
      count++;
  }
  scx_bpf_put_cpumask(online);
  return count;
}

/* The first `slo_limit` online CPUs are memcached's, never fewer than the floor nor more than
 * are online. A missing map gives memcached every online CPU. */
static __noinline void assign_cores(void) {
  const struct cpumask *online;
  u32 nr = scx_bpf_nr_cpu_ids();
  u32 online_nr, want, given = 0, cpu, zero = 0, *limit;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  online_nr = count_online();
  limit = bpf_map_lookup_elem(&slo_limit, &zero);
  want = !limit ? online_nr : *limit;
  if (slo_floor && want < slo_floor)
    want = slo_floor;
  if (want > online_nr)
    want = online_nr;

  online = scx_bpf_get_online_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    assign_cpu(cpu, online, want, &given);
  }
  scx_bpf_put_cpumask(online);
}

#endif