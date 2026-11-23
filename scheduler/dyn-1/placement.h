/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Which cores belong to memcached. The first `slo_limit` online CPUs are
 * memcached's. Offline SMT siblings are skipped and must not consume a slot.
 * A limit of zero gives memcached no cores. A limit below `slo_floor` is
 * raised to the floor. A core that changes owner is preempted.
 */
#ifndef DYN1_PLACEMENT_H
#define DYN1_PLACEMENT_H

#include "shared.h"

/* Minimum memcached cores. Userspace sets this once, before load. Zero does
 * not raise the limit. */
DYN1_RODATA volatile u32 slo_floor;

// labels one CPU as either memcached's (CLASS_SLO) or sideload's (CLASS_SIDE)
static __noinline void assign_cpu(u32 cpu, const struct cpumask *online,
                                  u32 want, u32 *given) {
  // given = how many online CPUs have already been given to memcached during
  // this pass
  u32 key = cpu, next, *slot;
  // false if it's the offlined thread (SMT disabled)
  bool on = bpf_cpumask_test_cpu(cpu, online);

  slot = bpf_map_lookup_elem(&cpu_class, &key);
  if (!slot) // failed to lookup
    return;

  if (on && *given < want) {
    next = CLASS_SLO;
    (*given)++;
  } else {
    next = CLASS_SIDE;
  }
  if (*slot == next)
    return;

  // updates cpu_class map
  *slot = next;

  // force that CPU to reschedule now
  // W/o it, a task from class that just lost the core would keep running
  // until its 1 ms slice ran out or it blocked.
  // An idle CPU would stay idle until something woke it.
  // With kick, current task is preempted and put back on its own class's queue.
  if (on)
    scx_bpf_kick_cpu(cpu, SCX_KICK_PREEMPT);
}

/* The first `slo_limit` online CPUs are memcached's. SMT siblings are offline
 * and must not consume a slot. A limit of zero leaves every core for the
 * side load. A missing map gives memcached every online CPU. */
static __noinline void assign_cores(void) {
  const struct cpumask *online;
  // [0, nr)
  u32 nr = scx_bpf_nr_cpu_ids();
  u32 online_nr = 0, want, given = 0, cpu, zero = 0, *limit;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  online = scx_bpf_get_online_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    // check if the cpu is online (in mask)
    if (bpf_cpumask_test_cpu(cpu, online))
      online_nr++;
  }

  limit = bpf_map_lookup_elem(&slo_limit, &zero);

  // A missing map keeps every online CPU. Zero is zero cores.
  want = !limit ? online_nr : *limit;
  if (slo_floor && want < slo_floor)
    want = slo_floor;
  if (want > online_nr)
    want = online_nr;

  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    assign_cpu(cpu, online, want, &given);
  }

  // releases the online-CPU mask ptr
  scx_bpf_put_cpumask(online);
}

#endif
