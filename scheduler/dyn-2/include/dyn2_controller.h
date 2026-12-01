/* SPDX-License-Identifier: GPL-2.0 */
/**
 * @file dyn2_controller.h
 * @brief dyn-2 core controller: how many cores memcached should own next period.
 *
 * Plain C, no BPF helpers, no libc. The same header is included by scx_dyn2.bpf.c (from a
 * bpf_timer callback, every #DYN2_PERIOD_NS) and by the host tests, so the tested code is the
 * code that runs. Kernel typedefs (@c u32, @c u64) come from vmlinux.h in the BPF build and
 * from tests/common/host_bpf_compat.h in the host build.
 *
 * @par Inputs
 * Measured by the BPF glue over the last period (see ::dyn2_signal):
 * - @c delay_avg_ns: mean run-queue delay of memcached tasks (runnable -> running).
 * - @c util_pct: memcached busy time / (n cores * period), 0..100.
 * - @c p99_us / @c slo_us: latest memtier sample from the @c -f file (0 = none); a slow
 *   safety net only.
 *
 * @par Policy
 * Asymmetric on purpose, so it does not oscillate:
 * - <b>Grow fast</b>: delay above @c delay_hi, or util above @c util_hi: add cores this
 *   period, one per @c delay_hi of delay (at least one).
 * - <b>Shrink slow</b>: delay below @c delay_lo @b and util below @c util_lo for
 *   @c calm_periods periods in a row: give back one core. Anything else resets the calm count.
 * - <b>p99 guard</b>: p99 >= SLO: every core. p99 >= #DYN2_GUARD_PCT % of the SLO: never shrink.
 * - <b>Bounds</b>: @c floor <= n <= @c cap, always.
 *
 * @par Helpers
 * Also here, so the BPF glue has no arithmetic of its own:
 * - dyn2_signal_from_window(): one period's raw sums -> the signal above.
 * - dyn2_lend_ok(): whether memcached's idle cores may be lent to the side load.
 */
#ifndef DYN2_CONTROLLER_H
#define DYN2_CONTROLLER_H

#ifndef __always_inline
/** @brief Force inlining; defined here when neither vmlinux.h nor the host compat header did. */
#define __always_inline inline __attribute__((always_inline))
#endif

/**
 * @name Default tuning
 * Starting points to tune on the "changing" scenario, not measured optima.
 * @{
 */

/** @brief Controller period: 1 ms. */
#define DYN2_PERIOD_NS 1000000ULL
/** @brief 50 us of queueing: memcached is short of cores. */
#define DYN2_DELAY_HI_NS 50000ULL
/** @brief 10 us of queueing: memcached is comfortably served. */
#define DYN2_DELAY_LO_NS 10000ULL
/** @brief Utilisation (%) above which memcached gets more cores. */
#define DYN2_UTIL_HI_PCT 80
/** @brief Utilisation (%) below which a period counts as calm. */
#define DYN2_UTIL_LO_PCT 40
/** @brief Calm periods in a row before giving a core back (50 periods = 50 ms). */
#define DYN2_CALM_PERIODS 50
/** @brief p99 at or above this share (%) of the SLO blocks shrinking. */
#define DYN2_GUARD_PCT 80
/** @} */

/**
 * @brief Controller configuration (thresholds and bounds).
 *
 * Filled with defaults by dyn2_ctrl_cfg_default(); individual fields may then be overridden
 * from the loader's command line.
 */
struct dyn2_ctrl_cfg {
  u64 delay_hi_ns;  /**< Mean queueing delay (ns) above which memcached grows. */
  u64 delay_lo_ns;  /**< Mean queueing delay (ns) below which a period may count as calm. */
  u32 util_hi_pct;  /**< Utilisation (%) above which memcached grows. */
  u32 util_lo_pct;  /**< Utilisation (%) below which a period may count as calm. */
  u32 calm_periods; /**< Calm periods in a row needed before shrinking by one core. */
  u32 floor;        /**< Minimum cores memcached owns; at least 1. */
  u32 cap;          /**< Maximum cores memcached owns: the number of cores under test. */
};

/**
 * @brief What the controller observed during one period.
 *
 * Built from raw per-period sums by dyn2_signal_from_window().
 */
struct dyn2_signal {
  u64 delay_avg_ns; /**< Mean run-queue delay of memcached tasks (runnable -> running), ns. */
  u32 util_pct;     /**< Memcached busy time over its cores' capacity, clamped to 0..100. */
  u32 p99_us;       /**< Latest memtier p99 in us; 0 = no sample. */
  u32 slo_us;       /**< Latency SLO in us; 0 = no SLO known, which turns the p99 guard off. */
};

/**
 * @brief Controller state carried from one period to the next.
 */
struct dyn2_ctrl {
  u32 n;    /**< Cores memcached owns now. */
  u32 calm; /**< Consecutive calm periods seen so far. */
};

/**
 * @brief Fill @p cfg with the default thresholds and the given bounds.
 *
 * A zero @p cap or @p floor is raised to 1, and @p floor is lowered to @p cap if it exceeds
 * it, so the result always satisfies 1 <= floor <= cap.
 *
 * @param[out] cfg   Configuration to initialise.
 * @param[in]  floor Minimum cores memcached may own (0 is treated as 1).
 * @param[in]  cap   Maximum cores memcached may own, normally the cores under test
 *                   (0 is treated as 1).
 */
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

/**
 * @brief Clamp a core count into [@c cfg->floor, @c cfg->cap].
 *
 * @param[in] n   Core count to clamp.
 * @param[in] cfg Configuration providing the bounds.
 * @return @p n limited to the configured bounds.
 */
static __always_inline u32 dyn2_clamp(u32 n, const struct dyn2_ctrl_cfg *cfg) {
  if (n < cfg->floor)
    return cfg->floor;
  if (n > cfg->cap)
    return cfg->cap;
  return n;
}

/**
 * @brief Whether the latest p99 is at or above @p pct percent of the SLO.
 *
 * The comparison is done in 64 bits so a large SLO cannot overflow.
 *
 * @param[in] s   Signal holding @c p99_us and @c slo_us.
 * @param[in] pct Threshold as a percentage of the SLO (100 = the SLO itself).
 * @return 1 if p99 >= pct% of the SLO, 0 otherwise. Always 0 when there is no sample
 *         (@c p99_us == 0) or no SLO (@c slo_us == 0).
 */
static __always_inline int dyn2_p99_at(const struct dyn2_signal *s, u32 pct) {
  if (!s->slo_us || !s->p99_us)
    return 0;
  return (u64)s->p99_us * 100 >= (u64)s->slo_us * pct;
}

/**
 * @brief Run one controller period and decide memcached's core count.
 *
 * Rules, checked in this order:
 * 
 * 1. SLO violated (p99 >= SLO): jump to @c cap and reset the calm count.
 * 
 * 2. Grow (delay > @c delay_hi_ns or util > @c util_hi_pct): add
 *    delay / @c delay_hi_ns cores, at least one, without passing @c cap; reset the calm count.
 * 
 * 3. Calm (delay < @c delay_lo_ns, util < @c util_lo_pct and p99 below
 *    #DYN2_GUARD_PCT % of the SLO): count the period; after @c calm_periods in a row, give
 *    back one core (never below @c floor) and restart the count.
 * 
 * 4. In between: keep the current count and reset the calm count.
 *
 * The previous count is clamped to the bounds first, so a changed @p cfg takes effect at once.
 *
 * @param[in,out] c   Controller state; @c n and @c calm are updated.
 * @param[in]     cfg Thresholds and bounds.
 * @param[in]     s   What was observed during the period.
 * @return The new core count (also stored in @c c->n).
 */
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

/**
 * @brief Turn one period's raw sums into a ::dyn2_signal.
 *
 * During the period, @p delay_cnt memcached tasks started running after waiting @p delay_sum
 * ns in total, and memcached ran for @p busy_ns on its @p n cores.
 *
 * @param[out] s         Signal to fill.
 * @param[in]  delay_sum Total run-queue delay of memcached tasks, ns.
 * @param[in]  delay_cnt Number of memcached tasks that started running (0 gives a delay of 0).
 * @param[in]  busy_ns   Time memcached spent running on its cores, ns.
 * @param[in]  n         Cores memcached owned during the period.
 * @param[in]  period_ns Length of the period, ns.
 * @param[in]  p99_us    Latest memtier p99 in us (0 = no sample).
 * @param[in]  slo_us    Latency SLO in us (0 = none).
 *
 * @note Utilisation is busy_ns * 100 / (n * period_ns), clamped to 100; it is 0 when the
 *       capacity is 0.
 */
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

/**
 * @brief Whether memcached's idle cores may be lent to the side load this period.
 *
 * Lending is allowed only while memcached is comfortably served: not queueing past
 * @c delay_hi_ns, its cores not past @c util_hi_pct, and p99 below #DYN2_GUARD_PCT % of the
 * SLO. Under pressure the cores stay free for memcached's next wake-up instead of being
 * preempted back from a borrower.
 *
 * @param[in] s         What was observed during the period.
 * @param[in] cfg       Thresholds.
 * @param[in] borrow_on Non-zero if borrowing is enabled at all.
 * @return 1 if idle memcached cores may be lent, 0 otherwise.
 */
static __always_inline int dyn2_lend_ok(const struct dyn2_signal *s,
                                        const struct dyn2_ctrl_cfg *cfg, u32 borrow_on) {
  if (!borrow_on)
    return 0;
  if (s->delay_avg_ns > cfg->delay_hi_ns || s->util_pct > cfg->util_hi_pct)
    return 0;
  return !dyn2_p99_at(s, DYN2_GUARD_PCT);
}

#endif /* DYN2_CONTROLLER_H */