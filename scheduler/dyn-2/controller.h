/* SPDX-License-Identifier: GPL-2.0 */
/**
 * @file controller.h
 * @brief Step 3: BPF glue that runs the core controller in the kernel, from a @c bpf_timer
 *        every ::ctrl_period_ns (1 ms).
 *
 * @par Signal
 * Measured on memcached tasks only:
 * - Queueing delay: runnable/enqueued -> running, summed over the period
 *   (ctrl_note_waiting(), ctrl_note_running()).
 * - Busy time: running -> stopping, summed over the period (ctrl_note_running(),
 *   ctrl_note_stopping()).
 *
 * @par Each period
 * The timer turns the sums into a signal (dyn2_signal_from_window()), takes one controller
 * step (dyn2_ctrl_step()), writes the new count to @c slo_limit, and relabels the cores when it
 * changed. The memtier p99 forwarded by the loader (@c slo_guard) is only a safety net.
 *
 * All arithmetic and every decision is in include/dyn2_controller.h, tested on the host.
 */
#ifndef DYN2_CONTROLLER_H_GLUE
#define DYN2_CONTROLLER_H_GLUE

#include "shared.h"
#include "placement.h"
#include "dyn2_controller.h"

#ifndef CLOCK_MONOTONIC
/** @brief Clock ID for bpf_timer_init(), in case vmlinux.h does not provide it. */
#define CLOCK_MONOTONIC 1
#endif

/**
 * @name Loader options
 * Set before load. For the threshold options, zero keeps the default from dyn2_controller.h.
 * @{
 */
/** @brief Loader @c -c: test-set size, the most cores memcached may own; 0 = every online CPU. */
DYN2_RODATA volatile u32 slo_cap;                       /* -c: test-set size, 0 = every online CPU */
/** @brief Controller period, ns (default 1 ms). Never shorter than ::CTRL_MIN_PERIOD_NS. */
DYN2_RODATA volatile u64 ctrl_period_ns = DYN2_PERIOD_NS;
/** @brief Overrides dyn2_ctrl_cfg::delay_hi_ns when non-zero. */
DYN2_RODATA volatile u64 ctrl_delay_hi_ns = DYN2_DELAY_HI_NS;
/** @brief Overrides dyn2_ctrl_cfg::delay_lo_ns when non-zero. */
DYN2_RODATA volatile u64 ctrl_delay_lo_ns = DYN2_DELAY_LO_NS;
/** @brief Overrides dyn2_ctrl_cfg::util_hi_pct when non-zero. */
DYN2_RODATA volatile u32 ctrl_util_hi_pct = DYN2_UTIL_HI_PCT;
/** @brief Overrides dyn2_ctrl_cfg::util_lo_pct when non-zero. */
DYN2_RODATA volatile u32 ctrl_util_lo_pct = DYN2_UTIL_LO_PCT;
/** @brief Overrides dyn2_ctrl_cfg::calm_periods when non-zero. */
DYN2_RODATA volatile u32 ctrl_calm_periods = DYN2_CALM_PERIODS;
/** @brief Step 4 switch (borrowing.h); read here because lending depends on the controller's
 *  signal. 0 = never lend. */
DYN2_RODATA volatile u32 borrow_on = 1;
/** @} */

/** @brief Shortest timer period allowed (100 us), whatever ::ctrl_period_ns says. */
#define CTRL_MIN_PERIOD_NS 100000ULL

/** @brief Value of the @c ctrl_timer map: the controller's timer. */
struct ctrl_timer_val {
  struct bpf_timer timer; /**< Fires ctrl_timerfn() every period. */
};

/** @brief Single-entry array map holding the controller's @c bpf_timer. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, struct ctrl_timer_val);
  __uint(max_entries, 1);
} ctrl_timer SEC(".maps");

/**
 * @name Current period's sums
 * Added to atomically from any CPU; read and reset by ctrl_tick().
 * @{
 */
DYN2_GLOBAL u64 win_delay_sum, /**< Total queueing delay of memcached tasks, ns. */
    win_delay_cnt,             /**< Number of memcached tasks whose wait ended. */
    win_busy_ns;               /**< Total time memcached tasks spent running, ns. */
/** @} */
 
/** @brief Controller state (cores memcached owns, calm count). Only the timer callback
 *  writes it after init. */
DYN2_GLOBAL struct dyn2_ctrl ctrl;
/** @brief Controller thresholds and bounds, set once by ctrl_init(). */
DYN2_GLOBAL struct dyn2_ctrl_cfg ctrl_cfg;
/** @brief Whether idle memcached cores may be lent to the side load right now (read by
 *  borrowing.h). Updated every period. */
DYN2_GLOBAL u32 lend_ok;

/**
 * @brief Current time for task timestamps.
 *
 * @return bpf_ktime_get_ns(), or 1 if it returned 0, since 0 means "no timestamp" in
 *         ::task_ctx.
 */
static __always_inline u64 ctrl_now(void) {
  u64 now = bpf_ktime_get_ns();

  return now ? now : 1; /* 0 means "no timestamp" in task_ctx */
}

/**
 * @brief A memcached task starts waiting for a CPU: on wake-up, or put back on a queue.
 *
 * Stamps task_ctx::enq_ts unless the task is already waiting. Does nothing for other classes.
 *
 * @param[in,out] task The task's context.
 */
static __always_inline void ctrl_note_waiting(struct task_ctx *task) {
  if (task->class == CLASS_SLO && !task->enq_ts)
    task->enq_ts = ctrl_now();
}

/**
 * @brief A memcached task gets a CPU: its wait ends and its busy time starts.
 *
 * If the task was waiting, adds its wait to ::win_delay_sum, counts it in ::win_delay_cnt and
 * clears task_ctx::enq_ts. Then stamps task_ctx::run_start. Does nothing for other classes.
 *
 * @param[in,out] task The task's context.
 */
static __always_inline void ctrl_note_running(struct task_ctx *task) {
  u64 now;

  if (task->class != CLASS_SLO)
    return;
  now = ctrl_now();
  if (task->enq_ts) {
    if (now > task->enq_ts)
      __sync_fetch_and_add(&win_delay_sum, now - task->enq_ts);
    __sync_fetch_and_add(&win_delay_cnt, 1);
    task->enq_ts = 0;
  }
  task->run_start = now;
}

/**
 * @brief A task leaves its CPU.
 *
 * Adds the time it ran to ::win_busy_ns (only memcached tasks have task_ctx::run_start set)
 * and clears task_ctx::run_start. A memcached task that is still runnable (preempted, slice
 * over) starts waiting again.
 *
 * @param[in,out] task           The task's context.
 * @param[in]     still_runnable Whether the task stays runnable after leaving the CPU.
 */
static __always_inline void ctrl_note_stopping(struct task_ctx *task, bool still_runnable) {
  u64 now = ctrl_now();

  if (task->run_start) {
    if (now > task->run_start)
      __sync_fetch_and_add(&win_busy_ns, now - task->run_start);
    task->run_start = 0;
  }
  if (still_runnable)
    ctrl_note_waiting(task);
}

/**
 * @brief A task blocks or exits: it is not waiting for a CPU any more.
 *
 * Clears task_ctx::enq_ts so the next wait starts from a fresh timestamp.
 *
 * @param[in,out] task The task's context.
 */
static __always_inline void ctrl_note_quiescent(struct task_ctx *task) { task->enq_ts = 0; }

/**
 * @brief Run one controller period.
 *
 * Atomically takes and resets the period's sums, builds the signal against the cores memcached
 * owned during the period and the latest @c slo_guard sample, takes one dyn2_ctrl_step(), and
 * updates ::lend_ok. Writes the new count to @c slo_limit and the period's summary to
 * @c ctrl_report, then relabels the cores with assign_cores() if the count changed.
 *
 * @return The new memcached core count.
 */
static __noinline u32 ctrl_tick(void) {
  struct dyn2_signal signal;
  struct slo_guard_val *guard;
  struct ctrl_report_val *report;
  u32 zero = 0, prev, n, *limit;
  u64 sum, cnt, busy;

  guard = bpf_map_lookup_elem(&slo_guard, &zero);
  sum = __sync_lock_test_and_set(&win_delay_sum, 0);
  cnt = __sync_lock_test_and_set(&win_delay_cnt, 0);
  busy = __sync_lock_test_and_set(&win_busy_ns, 0);

  prev = ctrl.n;
  dyn2_signal_from_window(&signal, sum, cnt, busy, prev, ctrl_period_ns,
                          guard ? guard->p99_us : 0, guard ? guard->slo_us : 0);
  n = dyn2_ctrl_step(&ctrl, &ctrl_cfg, &signal);
  lend_ok = dyn2_lend_ok(&signal, &ctrl_cfg, borrow_on);

  limit = bpf_map_lookup_elem(&slo_limit, &zero);
  if (limit)
    *limit = n;
  report = bpf_map_lookup_elem(&ctrl_report, &zero);
  if (report) {
    report->delay_avg_ns = signal.delay_avg_ns;
    report->util_pct = signal.util_pct;
    report->n = n;
    report->lend = lend_ok;
    report->periods++;
  }
  if (n != prev)
    assign_cores(ASSIGN_FROM_TIMER);
  return n;
}

/**
 * @brief Timer callback: run one period with ctrl_tick(), then re-arm the timer.
 *
 * The next expiry is ::ctrl_period_ns from now, never less than ::CTRL_MIN_PERIOD_NS.
 *
 * @param[in] map   The @c ctrl_timer map (unused).
 * @param[in] key   Key of the timer's entry (unused).
 * @param[in] timer The timer to re-arm.
 * @return Always 0.
 */
static int ctrl_timerfn(void *map, int *key, struct bpf_timer *timer) {
  (void)map;
  (void)key;
  ctrl_tick();
  bpf_timer_start(timer, ctrl_period_ns < CTRL_MIN_PERIOD_NS ? CTRL_MIN_PERIOD_NS : ctrl_period_ns,
                  0);
  return 0;
}

/**
 * @brief At attach: configure the controller, start memcached at the floor, start the timer.
 *
 * The cap is ::slo_cap limited to the online CPUs (every online CPU when ::slo_cap is 0); the
 * floor is ::slo_floor. Non-zero threshold options override the defaults. Memcached starts with
 * the floor, written to @c slo_limit, and lending starts as ::borrow_on allows.
 *
 * @return 0 on success; -ESRCH if the timer map entry is missing; otherwise the error from
 *         bpf_timer_init(), bpf_timer_set_callback() or bpf_timer_start().
 */
static __noinline s32 ctrl_init(void) {
  struct ctrl_timer_val *t;
  u32 zero = 0, online = count_online(), cap, *limit;
  s32 ret;

  cap = slo_cap && slo_cap < online ? slo_cap : online;
  dyn2_ctrl_cfg_default(&ctrl_cfg, slo_floor, cap);
  if (ctrl_delay_hi_ns)
    ctrl_cfg.delay_hi_ns = ctrl_delay_hi_ns;
  if (ctrl_delay_lo_ns)
    ctrl_cfg.delay_lo_ns = ctrl_delay_lo_ns;
  if (ctrl_util_hi_pct)
    ctrl_cfg.util_hi_pct = ctrl_util_hi_pct;
  if (ctrl_util_lo_pct)
    ctrl_cfg.util_lo_pct = ctrl_util_lo_pct;
  if (ctrl_calm_periods)
    ctrl_cfg.calm_periods = ctrl_calm_periods;
  ctrl.n = ctrl_cfg.floor;
  ctrl.calm = 0;
  lend_ok = borrow_on;
  win_delay_sum = win_delay_cnt = win_busy_ns = 0;

  limit = bpf_map_lookup_elem(&slo_limit, &zero);
  if (limit)
    *limit = ctrl.n;

  t = bpf_map_lookup_elem(&ctrl_timer, &zero);
  if (!t)
    return -ESRCH;
  ret = bpf_timer_init(&t->timer, &ctrl_timer, CLOCK_MONOTONIC);
  if (ret)
    return ret;
  ret = bpf_timer_set_callback(&t->timer, ctrl_timerfn);
  if (ret)
    return ret;
  return bpf_timer_start(&t->timer,
                         ctrl_period_ns < CTRL_MIN_PERIOD_NS ? CTRL_MIN_PERIOD_NS : ctrl_period_ns,
                         0);
}

#endif /* DYN2_CONTROLLER_H_GLUE */