/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Utilization of the cores memcached holds. p99 stays flat while those cores
 * still have spare time, so it cannot say whether one core can be given
 * back. This can.
 *
 * Each note is one controller tick (10 ms): idle and total tick counts,
 * summed across the memcached cores for that tick (no moving window).
 *
 * - Shedding is allowed when utilization < remove_below_pct (default 60%).
 * - A core is added when utilization > add_over_pct (default 80%).
 *
 * No sample does neither.
 */
#ifndef DYN1_UTILIZATION_H
#define DYN1_UTILIZATION_H

#include <linux/types.h>
#include <stdbool.h>

static __u64 idle_accum;
static __u64 idle_total;
static __u32 util_add_over_pct = 80;
static __u32 util_remove_below_pct = 60;
/* Bumped when the core set changes so the sampler drops its baselines. */
static __u32 idle_epoch;

static inline void idle_reset(void) {
  idle_accum = 0;
  idle_total = 0;
  idle_epoch++;
}

/* Thresholds are 1..99. Anything else uses the 80% / 60% defaults. */
static inline void idle_init(__u32 add_over_pct, __u32 remove_below_pct) {
  if (add_over_pct < 1 || add_over_pct > 99)
    add_over_pct = 80;
  if (remove_below_pct < 1 || remove_below_pct > 99)
    remove_below_pct = 60;
  util_add_over_pct = add_over_pct;
  util_remove_below_pct = remove_below_pct;
  idle_reset();
}

static inline void idle_note(__u64 idle, __u64 total) {
  if (total == 0)
    return;
  if (idle > total)
    idle = total;
  idle_accum = idle;
  idle_total = total;
}

/* Percent idle in the latest sample. 0 before the first sample. */
static inline __u32 idle_percent(void) {
  if (idle_total == 0)
    return 0;
  return (__u32)((idle_accum * 100ull) / idle_total);
}

/* Percent utilization in the latest sample. 0 before the first sample. */
static inline __u32 util_percent(void) {
  if (idle_total == 0)
    return 0;
  return (__u32)(((idle_total - idle_accum) * 100ull) / idle_total);
}

/* True when the latest sample is busier than util_add_over_pct. */
static inline bool idle_needs_core(void) {
  if (idle_total == 0)
    return false;
  return idle_accum * 100ull < idle_total * (100ull - util_add_over_pct);
}

/* True when utilization in the latest sample is below util_remove_below_pct. */
static inline bool idle_allows_shed(__u32 cores) {
  if (cores < 2 || idle_total == 0)
    return false;
  return idle_accum * 100ull > idle_total * (100ull - util_remove_below_pct);
}

#endif
