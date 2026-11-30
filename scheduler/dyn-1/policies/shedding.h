/* SPDX-License-Identifier: GPL-2.0 */
/*
 * When a core may move from memcached to the side load. At most one core,
 * and not through the minimum for this p99. A configured stop is an absolute
 * p99 in microseconds (experiment.config.shedding.stop-at-p99-above-ms). Without
 * one, shedding stops at 60% of the SLO. The cooldown is milliseconds since
 * the last core change. The idle window has to agree as well: the cores
 * that would remain must stay at or under the utilization cap.
 */
#ifndef DYN1_SHEDDING_H
#define DYN1_SHEDDING_H

#include <linux/types.h>
#include <stdbool.h>
#include <time.h>

#include "idle.h"
#include "minimum_cores.h"

/* Monotonic ms of the last core change that starts the shed cooldown. */
static __u64 last_shed_ms;
static __u32 shed_cooldown_ms = 3000;
static __u32 shed_stop_above_us;
static bool shed_stop_set;

static inline __u64 mono_ms(void) {
  struct timespec now;

  clock_gettime(CLOCK_MONOTONIC, &now);
  return (__u64)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static inline void shedding_init(__u32 cooldown_ms, bool stop_set,
                                 __u32 stop_above_us, __u32 idle_cap_pct) {
  shed_cooldown_ms = cooldown_ms;
  shed_stop_set = stop_set;
  shed_stop_above_us = stop_above_us;
  idle_init(idle_cap_pct, cooldown_ms);
}

static inline bool shedding_p99_allows(__u32 p99_us, __u32 slo_us) {
  __u32 stop = shed_stop_set ? shed_stop_above_us
                             : slo_us - (slo_us * 2) / 5;

  return p99_us < stop;
}

static inline void shedding_note_growth(void) {
  last_shed_ms = mono_ms();
  idle_reset();
}

/* One shed step. A limit that grew since `previous` restarts the cooldown
 * before any core is given back. */
static inline __u32 shedding_apply(__u32 limit, __u32 p99_us, __u32 slo_us,
                                   __u32 previous) {
  __u32 low = minimum_for(p99_us, slo_us);

  if (limit > previous)
    last_shed_ms = mono_ms();
  /* p99 under the stop, idle headroom, and the cooldown. All three. */
  if (shedding_p99_allows(p99_us, slo_us) && limit > low &&
      idle_allows_shed(limit)) {
    __u64 now = mono_ms();

    if (last_shed_ms == 0 || now - last_shed_ms >= shed_cooldown_ms) {
      limit--;
      last_shed_ms = now;
      idle_reset();
    }
  }
  return limit;
}

#endif
