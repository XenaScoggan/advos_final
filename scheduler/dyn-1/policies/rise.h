/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Cores added because this p99 is higher than the previous sample. The first
 * sample has nothing to compare, so it adds none. A configured step
 * (experiment.config.rise.add-core-every-x-ms) is absolute, in the same unit
 * as the feedback p99: a rise of 200 with a step of 100 adds 2 cores.
 * Without a step, one core is added per 10% of the SLO.
 */
#ifndef DYN1_RISE_H
#define DYN1_RISE_H

#include <linux/types.h>
#include <stdbool.h>

/* The previous sample. A rise since that p99 adds cores. */
static __u32 p99_window[1];
static __u32 p99_window_len;
static __u32 rise_every_us;
static bool rise_every_set;
static bool rise_enabled = true;

static inline void rise_init(bool enabled, bool configured, __u32 every_us) {
  rise_enabled = enabled;
  rise_every_set = configured;
  rise_every_us = every_us;
}

/* Cores to add for this new sample, then remember it. */
static inline __u32 rise_cores(__u32 p99_us, __u32 slo_us) {
  __u32 ago, step, add = 0;

  if (!rise_enabled)
    return 0;
  ago = p99_window_len == 1 ? p99_window[0] : 0;

  if (ago != 0 && p99_us > ago) {
    step = rise_every_set ? rise_every_us : slo_us / 10;
    if (step == 0)
      step = 1;
    add = (p99_us - ago) / step;
  }
  p99_window[0] = p99_us;
  p99_window_len = 1;
  return add;
}

#endif
