/* SPDX-License-Identifier: GPL-2.0 */
/*
 * How many cores memcached gets. The loader reads a memtier line and calls
 * policy_on_feedback() every 100 ms. A new seq can add several cores for a
 * fast rise. Until the next line, the same p99 keeps stepping one core per
 * call. Giving a core to the side load waits out the cooldown, and taking a
 * core back restarts that wait.
 *
 * The floor is policies/floor.h. Half is the immediate step when p99 reaches
 * half the SLO. A tiny set with no configured floor stays at one core.
 */
#ifndef DYN1_POLICY_H
#define DYN1_POLICY_H

#include <linux/types.h>
#include <time.h>

static __u32 feedback_seq;
static __u32 feedback_p99_us;
static __u32 feedback_slo_us;
/* The previous one-second p99. A rise since that sample adds cores. */
static __u32 p99_window[1];
static __u32 p99_window_len;
static __u32 slo_limit;
static __u32 slo_cap;
#include "floor.h"
/* p99 at or above half the SLO jumps the limit up to here. */
static __u32 slo_half;
/* Monotonic ms of the last core change that starts the shed cooldown. */
static __u64 last_shed_ms;

static inline __u64 mono_ms(void) {
  struct timespec now;

  clock_gettime(CLOCK_MONOTONIC, &now);
  return (__u64)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static inline void policy_init(bool floor_set, __u32 floor_cores) {
  floor_init(floor_set, floor_cores, slo_cap);
  slo_half = floor_at_least(slo_cap / 2);
  slo_limit = slo_floor;
}

static inline void policy_on_feedback(__u32 seq, __u32 p99_us, __u32 slo_us) {
  __u32 ago, step, add, previous;

  add = 0;
  previous = slo_limit;
  if (seq != feedback_seq) {
    feedback_seq = seq;
    feedback_p99_us = p99_us;
    feedback_slo_us = slo_us;

    /* Each 10% of the SLO in the rise since the previous second is one more core. */
    ago = p99_window_len == 1 ? p99_window[0] : 0;
    if (ago != 0 && p99_us > ago) {
      step = slo_us / 10;
      if (step == 0)
        step = 1;
      add = (p99_us - ago) / step;
    }
    p99_window[0] = p99_us;
    p99_window_len = 1;
  }

  if (add == 0 && feedback_p99_us >= feedback_slo_us - feedback_slo_us / 5)
    add = 1;
  /* One step, not one core per tick. Below this, shedding may continue. */
  if (feedback_p99_us >= feedback_slo_us / 2 && slo_limit < slo_half)
    slo_limit = slo_half;
  if (add > 0) {
    if (slo_limit < slo_cap) {
      __u32 room = slo_cap - slo_limit;

      if (add > room)
        add = room;
      slo_limit += add;
    }
  } else if (feedback_p99_us < feedback_slo_us - (feedback_slo_us * 2) / 5 &&
             floor_above(slo_limit)) {
    /* At or above half the SLO, do not shed through the half-core line. */
    __u32 low = floor_at_least(feedback_p99_us >= feedback_slo_us / 2 ? slo_half
                                                                     : slo_floor);

    if (slo_limit > low) {
      __u64 now = mono_ms();

      if (last_shed_ms == 0 || now - last_shed_ms >= 3000) {
        slo_limit--;
        last_shed_ms = now;
      }
    }
  }
  if (slo_limit > previous)
    last_shed_ms = mono_ms();
}

#endif
