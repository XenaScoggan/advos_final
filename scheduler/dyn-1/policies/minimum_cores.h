/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The fewest cores memcached keeps at the current p99. A configured list
 * (loader -M, experiment.config.minimum-cores) is pairs of "p99 at or above
 * this" and a core count. The count in force is the largest one whose line
 * the p99 has reached. The line at 0 is the floor: where the limit starts,
 * and where shedding stops while p99 is under every later line.
 *
 * With no list, -F is that floor (a quarter of the test set when -F is
 * omitted, at least one core). p99 at or above half the SLO raises the
 * minimum to half the test set. The half line cannot sit below the floor.
 */
#ifndef DYN1_MINIMUM_CORES_H
#define DYN1_MINIMUM_CORES_H

#include <linux/types.h>
#include <stdbool.h>

#include "utilization.h"

#define MIN_LEVELS 64

static __u32 slo_floor;
/* Unconfigured half-SLO step. A configured list does not use this. */
static __u32 slo_half;

struct min_level {
  __u32 above_us;
  __u32 cores;
};

static struct min_level min_levels[MIN_LEVELS];
static __u32 min_level_nr;
static bool minimum_use_util;

static inline void minimum_add(__u32 above_us, __u32 cores) {
  if (min_level_nr >= MIN_LEVELS)
    return;
  min_levels[min_level_nr].above_us = above_us;
  min_levels[min_level_nr].cores = cores;
  min_level_nr++;
}

static inline __u32 minimum_clamp(__u32 cores, __u32 cap) {
  if (cores < 1)
    cores = 1;
  if (cores > cap)
    cores = cap;
  return cores;
}

static inline void minimum_init(bool use_util, bool floor_set, __u32 floor_cores,
                                __u32 cap) {
  __u32 i, half;

  minimum_use_util = use_util;

  if (min_level_nr == 0) {
    slo_floor = floor_set ? floor_cores : cap / 4;
  } else {
    slo_floor = 1;
    for (i = 0; i < min_level_nr; ++i) {
      min_levels[i].cores = minimum_clamp(min_levels[i].cores, cap);
      if (min_levels[i].above_us == 0 && min_levels[i].cores > slo_floor)
        slo_floor = min_levels[i].cores;
    }
  }
  slo_floor = minimum_clamp(slo_floor, cap);
  half = cap / 2;
  slo_half = half < slo_floor ? slo_floor : half;
  if (slo_half > cap)
    slo_half = cap;
}

/* Cores the limit may not sit under for this sample. */
static inline __u32 minimum_for(__u32 p99_us, __u32 slo_us) {
  __u32 cores, i, metric;

  if (min_level_nr == 0) {
    if (minimum_use_util)
      return slo_floor;
    return p99_us >= slo_us / 2 ? slo_half : slo_floor;
  }
  metric = minimum_use_util ? util_percent() : p99_us;
  cores = slo_floor;
  for (i = 0; i < min_level_nr; ++i)
    if (metric >= min_levels[i].above_us && min_levels[i].cores > cores)
      cores = min_levels[i].cores;
  return cores;
}

#endif
