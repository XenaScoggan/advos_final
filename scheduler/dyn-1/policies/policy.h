/* SPDX-License-Identifier: GPL-2.0 */
/*
 * How many cores memcached gets. The loader reads a memtier line and calls
 * policy_on_feedback() every 10 ms. A new seq can add several cores for a
 * fast rise. Until the next line, the same p99 keeps stepping one core per
 * call. A full window busier than the utilization cap adds one core even
 * when p99 is flat. Giving a core to the side load needs the idle window to
 * say the cores left behind stay under the cap, and then waits out the
 * cooldown while that stays true. Taking a core back clears the window.
 *
 * The minimum for the current p99 is policies/minimum_cores.h. With no
 * configured list that is the floor, then half the test set once p99 reaches
 * half the SLO. A tiny set with no configured floor stays at one core.
 */
#ifndef DYN1_POLICY_H
#define DYN1_POLICY_H

#include <linux/types.h>

static __u32 feedback_seq;
static __u32 feedback_p99_us;
static __u32 feedback_slo_us;
static __u32 slo_limit;
static __u32 slo_cap;
static bool policy_p99_sampling = true;
#include "minimum_cores.h"
#include "rise.h"
#include "shedding.h"

static inline void policy_init(bool p99_sampling, bool floor_set,
                               __u32 floor_cores, __u32 shed_cooldown_ms,
                               bool shed_stop_set, __u32 shed_stop_above_us,
                               __u32 add_over_pct, __u32 remove_below_pct,
                               bool rise_set, __u32 rise_every_us) {
  policy_p99_sampling = p99_sampling;
  minimum_init(!p99_sampling, floor_set, floor_cores, slo_cap);
  shedding_init(p99_sampling, shed_cooldown_ms, shed_stop_set,
                shed_stop_above_us, add_over_pct, remove_below_pct);
  rise_init(p99_sampling, rise_set, rise_every_us);
  slo_limit = slo_floor;
}

static inline void policy_on_feedback(__u32 seq, __u32 p99_us, __u32 slo_us) {
  __u32 add, previous;

  add = 0;
  previous = slo_limit;
  if (policy_p99_sampling) {
    if (seq != feedback_seq) {
      feedback_seq = seq;
      feedback_p99_us = p99_us;
      feedback_slo_us = slo_us;
      add = rise_cores(p99_us, slo_us);
    }

    if (add == 0 && feedback_p99_us >= feedback_slo_us - feedback_slo_us / 5)
      add = 1;
  }
  /* One core when the current set has stayed
   * over the utilization cap. */
  if (add == 0 && slo_limit < slo_cap && idle_needs_core())
    add = 1;
  /* One step up to the minimum for this p99, not
   * one core per tick. */
  if (slo_limit < minimum_for(feedback_p99_us, feedback_slo_us))
    slo_limit = minimum_for(feedback_p99_us, feedback_slo_us);
  if (add > 0 && slo_limit < slo_cap) {
    __u32 room = slo_cap - slo_limit;

    if (add > room)
      add = room;
    slo_limit += add;
  }
  if (slo_limit > previous)
    shedding_note_growth();
  if (add == 0)
    slo_limit =
        shedding_apply(slo_limit, feedback_p99_us, feedback_slo_us, previous);
}

#endif
