/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Idle time on the cores memcached holds. p99 stays flat while those cores
 * still have spare time, so it cannot say whether one core can be given
 * back. This can.
 *
 * Each note is one controller tick (100 ms): idle and total tick counts,
 * summed across the memcached cores. The window is one cooldown long, so
 * the average covers the same wait the shed timer enforces. Shedding needs
 * both. One idle tick does not fill the window, and a full window does not
 * shed until the cooldown has elapsed.
 *
 * A core may move when the work in that window would still fit on one fewer
 * core at or under the utilization cap (default 70%). The cores left behind
 * would then be at most that busy:
 *
 *   idle / total >= (100 - cap) / 100 + cap / (100 * cores)
 *
 * No sample, or a short window, does not shed.
 *
 * The same window grows the set when the cores memcached already holds stay
 * over the cap. p99 can sit still on a full set; one more core is added,
 * then the window starts over. Exactly at the cap does neither.
 */
#ifndef DYN1_IDLE_H
#define DYN1_IDLE_H

#include <linux/types.h>
#include <stdbool.h>

/* One sample per 100 ms tick. 128 covers a 12.8 s cooldown. */
#define IDLE_WINDOW 128

static __u64 idle_ring_idle[IDLE_WINDOW];
static __u64 idle_ring_total[IDLE_WINDOW];
static __u32 idle_len;
static __u32 idle_pos;
static __u64 idle_accum;
static __u64 idle_total;
static __u32 idle_cap_pct = 70;
static __u32 idle_need = 30;
/* Bumped when the core set changes so the sampler drops its baselines. */
static __u32 idle_epoch;

static inline void idle_reset(void) {
  idle_len = 0;
  idle_pos = 0;
  idle_accum = 0;
  idle_total = 0;
  idle_epoch++;
}

/* cap_pct is 1..99. Anything else is the 70% default. cooldown_ms sets how
 * many 100 ms samples the average keeps. */
static inline void idle_init(__u32 cap_pct, __u32 cooldown_ms) {
  if (cap_pct < 1 || cap_pct > 99)
    cap_pct = 70;
  idle_cap_pct = cap_pct;
  idle_need = cooldown_ms / 100;
  if (idle_need < 1)
    idle_need = 1;
  if (idle_need > IDLE_WINDOW)
    idle_need = IDLE_WINDOW;
  idle_reset();
}

static inline void idle_note(__u64 idle, __u64 total) {
  if (total == 0)
    return;
  if (idle > total)
    idle = total;
  if (idle_len == idle_need) {
    idle_accum -= idle_ring_idle[idle_pos];
    idle_total -= idle_ring_total[idle_pos];
  } else {
    idle_len++;
  }
  idle_ring_idle[idle_pos] = idle;
  idle_ring_total[idle_pos] = total;
  idle_accum += idle;
  idle_total += total;
  idle_pos++;
  if (idle_pos == idle_need)
    idle_pos = 0;
}

/* Percent idle in the current window. 0 before the first sample. */
static inline __u32 idle_percent(void) {
  if (idle_total == 0)
    return 0;
  return (__u32)((idle_accum * 100ull) / idle_total);
}

/* True when this window is busier than the cap. */
static inline bool idle_needs_core(void) {
  if (idle_len < idle_need || idle_total == 0)
    return false;
  return idle_accum * 100ull < idle_total * (100ull - idle_cap_pct);
}

/* True when dropping one core keeps the rest at or under the cap. */
static inline bool idle_allows_shed(__u32 cores) {
  __u64 spare, lhs, rhs;

  if (cores < 2 || idle_len < idle_need || idle_total == 0)
    return false;
  spare = (100ull - idle_cap_pct) * cores + idle_cap_pct;
  lhs = idle_accum * 100ull * cores;
  rhs = idle_total * spare;
  return lhs >= rhs;
}

#endif
