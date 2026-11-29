/* SPDX-License-Identifier: GPL-2.0 */
/*
 * dyn-2 core controller: how many cores memcached should own next period.
 *
 * Plain C, no BPF helpers, no libc. The same header is included by scx_dyn2.bpf.c (from a
 * bpf_timer callback, every DYN2_PERIOD_NS) and by the host tests, so the tested code is the
 * code that runs. Kernel typedefs (u32, u64) come from vmlinux.h in the BPF build and from
 * tests/common/host_bpf_compat.h in the host build.
 *
 * Inputs, measured by the BPF glue over the last period:
 *   delay_avg_ns  mean run-queue delay of memcached tasks (runnable -> running)
 *   util_pct      memcached busy time / (n cores * period), 0..100
 *   p99_us/slo_us latest memtier sample from the -f file (0 = none); a slow safety net only
 *
 * Policy, asymmetric on purpose so it does not oscillate:
 *   grow fast    delay above delay_hi, or util above util_hi: add cores this period,
 *                one per delay_hi of delay (at least one)
 *   shrink slow  delay below delay_lo AND util below util_lo for calm_periods periods in a row:
 *                give back one core; anything else resets the calm count
 *   p99 guard    p99 >= slo: every core; p99 >= 80% of slo: never shrink
 *   bounds       floor <= n <= cap, always
 *
 * Also here, so the BPF glue has no arithmetic of its own:
 *   dyn2_signal_from_window()  one period's raw sums -> the signal above
 *   dyn2_lend_ok()             whether memcached's idle cores may be lent to the side load
 */
#ifndef DYN2_CONTROLLER_H
#define DYN2_CONTROLLER_H

#ifndef __always_inline
#define __always_inline inline __attribute__((always_inline))
#endif

/* Defaults. Starting points to tune on the "changing" scenario, not measured optima. */
#define DYN2_PERIOD_NS 1000000ULL      /* controller period: 1 ms */
#define DYN2_DELAY_HI_NS 50000ULL      /* 50 us of queueing: memcached is short of cores */
#define DYN2_DELAY_LO_NS 10000ULL      /* 10 us: comfortably served */
#define DYN2_UTIL_HI_PCT 80
#define DYN2_UTIL_LO_PCT 40
#define DYN2_CALM_PERIODS 50           /* 50 calm periods = 50 ms before giving a core back */
#define DYN2_GUARD_PCT 80              /* p99 at or above this share of the SLO blocks shrinking */

struct dyn2_ctrl_cfg {
  u64 delay_hi_ns;
  u64 delay_lo_ns;
  u32 util_hi_pct;
  u32 util_lo_pct;
  u32 calm_periods;
  u32 floor; /* at least 1 */
  u32 cap;   /* number of cores under test */
};

struct dyn2_signal {
  u64 delay_avg_ns;
  u32 util_pct;
  u32 p99_us; /* 0 = no sample */
  u32 slo_us; /* 0 = no SLO known: the guard is off */
};

struct dyn2_ctrl {
  u32 n;    /* cores memcached owns now */
  u32 calm; /* consecutive calm periods */
};

static __always_inline void dyn2_ctrl_cfg_default(struct dyn2_ctrl_cfg *cfg, u32 floor,
                                                  u32 cap) {
  cfg->delay_hi_ns = DYN2_DELAY_HI_NS;
  cfg->delay_lo_ns = DYN2_DELAY_LO_NS;
  cfg->util_hi_pct = DYN2_UTIL_HI_PCT;
  cfg->util_lo_pct = DYN2_UTIL_LO_PCT;
  cfg->calm_periods = DYN2_CALM_PERIODS;
  cfg->cap = cap ? cap : 1;
  cfg->floor = floor ? floor : 1;
  if (cfg->floor > cfg->cap)
    cfg->floor = cfg->cap;
}

static __always_inline u32 dyn2_clamp(u32 n, const struct dyn2_ctrl_cfg *cfg) {
  if (n < cfg->floor)
    return cfg->floor;
  if (n > cfg->cap)
    return cfg->cap;
  return n;
}

/* p99 at or above pct% of the SLO. Widened so a large SLO cannot overflow. */
static __always_inline int dyn2_p99_at(const struct dyn2_signal *s, u32 pct) {
  if (!s->slo_us || !s->p99_us)
    return 0;
  return (u64)s->p99_us * 100 >= (u64)s->slo_us * pct;
}

/* One controller period. Updates c->n and c->calm and returns the new n. */
static __always_inline u32 dyn2_ctrl_step(struct dyn2_ctrl *c, const struct dyn2_ctrl_cfg *cfg,
                                          const struct dyn2_signal *s) {
  u32 n = dyn2_clamp(c->n, cfg);

  /* Safety net: the SLO is already violated, take every core. */
  if (dyn2_p99_at(s, 100)) {
    c->n = cfg->cap;
    c->calm = 0;
    return c->n;
  }

  /* Grow fast: one core per delay_hi of queueing, at least one, never past the cap. */
  if (s->delay_avg_ns > cfg->delay_hi_ns || s->util_pct > cfg->util_hi_pct) {
    u64 add = cfg->delay_hi_ns ? s->delay_avg_ns / cfg->delay_hi_ns : 1;

    if (add < 1)
      add = 1;
    if (add > cfg->cap - n)
      add = cfg->cap - n;
    c->n = n + (u32)add;
    c->calm = 0;
    return c->n;
  }

  /* Shrink slowly: only after calm_periods calm periods in a row, one core at a time. */
  if (s->delay_avg_ns < cfg->delay_lo_ns && s->util_pct < cfg->util_lo_pct &&
      !dyn2_p99_at(s, DYN2_GUARD_PCT)) {
    c->calm++;
    if (c->calm >= cfg->calm_periods && n > cfg->floor) {
      n--;
      c->calm = 0;
    }
    c->n = n;
    return c->n;
  }

  /* In the band between the two thresholds: hold, and start counting calm again. */
  c->calm = 0;
  c->n = n;
  return c->n;
}

/* One period's raw sums -> signal. delay_cnt memcached tasks started running after waiting
 * delay_sum ns in total; memcached ran busy_ns on its n cores during period_ns. */
static __always_inline void dyn2_signal_from_window(struct dyn2_signal *s, u64 delay_sum,
                                                    u64 delay_cnt, u64 busy_ns, u32 n,
                                                    u64 period_ns, u32 p99_us, u32 slo_us) {
  u64 capacity = (u64)n * period_ns;
  u64 util;

  s->delay_avg_ns = delay_cnt ? delay_sum / delay_cnt : 0;
  util = capacity ? busy_ns * 100 / capacity : 0;
  s->util_pct = util > 100 ? 100 : (u32)util;
  s->p99_us = p99_us;
  s->slo_us = slo_us;
}

/* Lend idle memcached cores only while memcached is comfortably served: not queueing past
 * delay_hi, its cores not past util_hi, and p99 not near the SLO. Under pressure the cores stay
 * free for memcached's next wake-up instead of being preempted back from a borrower. */
static __always_inline int dyn2_lend_ok(const struct dyn2_signal *s,
                                        const struct dyn2_ctrl_cfg *cfg, u32 borrow_on) {
  if (!borrow_on)
    return 0;
  if (s->delay_avg_ns > cfg->delay_hi_ns || s->util_pct > cfg->util_hi_pct)
    return 0;
  return !dyn2_p99_at(s, DYN2_GUARD_PCT);
}

#endif /* DYN2_CONTROLLER_H */