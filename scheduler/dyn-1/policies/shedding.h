/* SPDX-License-Identifier: GPL-2.0 */
/*
 * When a core may move from memcached to the side load. At most one core,
 * and not through the floor. At or above half the SLO the limit also stays
 * at or above half the test set. A configured stop is an absolute p99 in
 * microseconds (experiment.config.shedding.stop-at-p99-above-ms). Without
 * one, shedding stops at 60% of the SLO. The cooldown is milliseconds since
 * the last core change.
 */
#ifndef DYN1_SHEDDING_H
#define DYN1_SHEDDING_H

#include <linux/types.h>
#include <stdbool.h>
#include <time.h>

#include "floor.h"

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
                                 __u32 stop_above_us) {
  shed_cooldown_ms = cooldown_ms;
  shed_stop_set = stop_set;
  shed_stop_above_us = stop_above_us;
}

static inline bool shedding_p99_allows(__u32 p99_us, __u32 slo_us) {
  __u32 stop = shed_stop_set ? shed_stop_above_us
                             : slo_us - (slo_us * 2) / 5;

  return p99_us < stop;
}

static inline void shedding_note_growth(void) { last_shed_ms = mono_ms(); }

/* One shed step. A limit that grew since `previous` restarts the cooldown. */
static inline __u32 shedding_apply(__u32 limit, __u32 p99_us, __u32 slo_us,
                                   __u32 half, __u32 previous) {
  if (shedding_p99_allows(p99_us, slo_us) && floor_above(limit)) {
    __u32 low = floor_at_least(p99_us >= slo_us / 2 ? half : slo_floor);
    __u64 now;

    if (limit > low) {
      now = mono_ms();
      if (last_shed_ms == 0 || now - last_shed_ms >= shed_cooldown_ms) {
        limit--;
        last_shed_ms = now;
      }
    }
  }
  if (limit > previous)
    last_shed_ms = mono_ms();
  return limit;
}

#endif
