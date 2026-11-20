/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The fewest cores memcached keeps. A configured count comes from the
 * runner (`-F`, experiment.config.floor). With no count, the floor is a
 * quarter of the test set. It is at least one core and never exceeds the
 * test set. Shedding stops at this line. The half-core step cannot sit
 * below it.
 */
#ifndef DYN1_FLOOR_H
#define DYN1_FLOOR_H

#include <linux/types.h>
#include <stdbool.h>

static __u32 slo_floor;

static inline void floor_init(bool configured, __u32 cores, __u32 cap) {
  slo_floor = configured ? cores : cap / 4;
  if (slo_floor < 1)
    slo_floor = 1;
  if (slo_floor > cap)
    slo_floor = cap;
}

/* Raise a core count that would otherwise sit under the floor. */
static inline __u32 floor_at_least(__u32 cores) {
  return cores < slo_floor ? slo_floor : cores;
}

static inline bool floor_above(__u32 limit) { return limit > slo_floor; }

#endif
