/* SPDX-License-Identifier: GPL-2.0 */
/*
 * When a core may move from memcached to the side load. At most one core,
 * and not through the minimum for this p99. A configured stop is an absolute
 * p99 in microseconds (experiment.config.shedding.stop-at-p99-above-ms).
 * Without one, shedding stops at 60% of the SLO. The idle window has to say the
 * cores left behind would stay at or under the utilization cap. That moment
 * starts the cooldown. The core moves only if the window still says so when
 * the cooldown ends, so a short idle gap does not shed.
 */
#ifndef DYN1_SHEDDING_H
#define DYN1_SHEDDING_H

#include <linux/types.h>
#include <stdbool.h>
#include <time.h>

#include "minimum_cores.h"
#include "utilization.h"

/* Monotonic ms of the last core change. The shed cooldown itself starts at
 * idle_ready_ms, the first tick the idle window allows a shed. */
static __u64 last_shed_ms;
static __u64 idle_ready_ms;
static __u32 shed_cooldown_ms = 3000;
static __u32 shed_stop_above_us;
static bool shed_stop_set;

static inline __u64 mono_ms(void) {
  struct timespec now;

  clock_gettime(CLOCK_MONOTONIC, &now);
  return (__u64)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static inline void shedding_init(__u32 cooldown_ms, bool stop_set,
                                 __u32 stop_above_us, __u32 add_over_pct,
                                 __u32 remove_below_pct) {
                                   shed_cooldown_ms = cooldown_ms;
                                   shed_stop_set = stop_set;
                                   shed_stop_above_us = stop_above_us;
                                   idle_ready_ms = 0;
                                   idle_init(add_over_pct, remove_below_pct,
                                             cooldown_ms);
                                 }

                                 static inline bool shedding_p99_allows(
                                     __u32 p99_us, __u32 slo_us) {
                                   __u32 stop = shed_stop_set
                                                    ? shed_stop_above_us
                                                    : slo_us - (slo_us * 2) / 5;

                                   return p99_us < stop;
                                 }

                                 static inline void shedding_note_growth(void) {
                                   last_shed_ms = mono_ms();
                                   idle_ready_ms = 0;
                                   idle_reset();
                                 }

                                 /* One shed step. The cooldown starts the first
                                  * tick the idle window allows it, and a break
                                  * in that window starts the wait over. */
                                 static inline __u32 shedding_apply(
                                     __u32 limit, __u32 p99_us, __u32 slo_us,
                                     __u32 previous) {
                                   __u32 low = minimum_for(p99_us, slo_us);
                                   __u64 now = mono_ms();

                                   if (limit > previous) {
                                     last_shed_ms = now;
                                     idle_ready_ms = 0;
                                   }
                                   if (!(shedding_p99_allows(p99_us, slo_us) &&
                                         limit > low &&
                                         idle_allows_shed(limit))) {
                                     idle_ready_ms = 0;
                                     return limit;
                                   }
                                   if (idle_ready_ms == 0) {
                                     idle_ready_ms = now;
                                     return limit;
                                   }
                                   if (now - idle_ready_ms < shed_cooldown_ms)
                                     return limit;
                                   limit--;
                                   last_shed_ms = now;
                                   idle_ready_ms = 0;
                                   idle_reset();
                                   return limit;
                                 }

#endif
