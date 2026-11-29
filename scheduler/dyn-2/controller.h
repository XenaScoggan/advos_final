/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Step 3: the core controller runs in the kernel, from a bpf_timer every ctrl_period_ns (1 ms).
 *
 * Signal, measured on memcached tasks only:
 *   queueing delay  runnable/enqueued -> running, summed over the period (ctrl_note_waiting/running)
 *   busy time       running -> stopping, summed over the period (ctrl_note_running/stopping)
 * Each period the timer turns the sums into a signal (dyn2_signal_from_window), takes one
 * controller step (dyn2_ctrl_step), writes the new count to slo_limit, and relabels the cores
 * when it changed. The memtier p99 forwarded by the loader (slo_guard) is only a safety net.
 *
 * All arithmetic and every decision is in include/dyn2_controller.h, tested on the host.
 */
#ifndef DYN2_CONTROLLER_H_GLUE
#define DYN2_CONTROLLER_H_GLUE

#include "shared.h"
#include "placement.h"
#include "dyn2_controller.h"

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
#endif

/* Loader options, set before load. Zero keeps the default from dyn2_controller.h. */
DYN2_RODATA volatile u32 slo_cap;                       /* -c: test-set size, 0 = every online CPU */
DYN2_RODATA volatile u64 ctrl_period_ns = DYN2_PERIOD_NS;
DYN2_RODATA volatile u64 ctrl_delay_hi_ns = DYN2_DELAY_HI_NS;
DYN2_RODATA volatile u64 ctrl_delay_lo_ns = DYN2_DELAY_LO_NS;
DYN2_RODATA volatile u32 ctrl_util_hi_pct = DYN2_UTIL_HI_PCT;
DYN2_RODATA volatile u32 ctrl_util_lo_pct = DYN2_UTIL_LO_PCT;
DYN2_RODATA volatile u32 ctrl_calm_periods = DYN2_CALM_PERIODS;
/* Step 4 switch, read here because lending depends on the controller's signal. */
DYN2_RODATA volatile u32 borrow_on = 1;

#define CTRL_MIN_PERIOD_NS 100000ULL

struct ctrl_timer_val {
  struct bpf_timer timer;
};

struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, struct ctrl_timer_val);
  __uint(max_entries, 1);
} ctrl_timer SEC(".maps");

/* The current period's sums, added to from any CPU. */
DYN2_GLOBAL u64 win_delay_sum, win_delay_cnt, win_busy_ns;
/* Only the timer callback writes these. */
DYN2_GLOBAL struct dyn2_ctrl ctrl;
DYN2_GLOBAL struct dyn2_ctrl_cfg ctrl_cfg;
/* May idle memcached cores be lent to the side load right now (borrowing.h reads it). */
DYN2_GLOBAL u32 lend_ok;

static __always_inline u64 ctrl_now(void) {
  u64 now = bpf_ktime_get_ns();

  return now ? now : 1; /* 0 means "no timestamp" in task_ctx */
}

/* A memcached task starts waiting for a CPU: on wake-up, or put back on a queue. */
static __always_inline void ctrl_note_waiting(struct task_ctx *task) {
  if (task->class == CLASS_SLO && !task->enq_ts)
    task->enq_ts = ctrl_now();
}

/* A memcached task gets a CPU: its wait ends and its busy time starts. */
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

/* A task leaves its CPU. A memcached task still runnable (preempted, slice over) waits again. */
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

/* A task blocks or exits: it is not waiting for a CPU any more. */
static __always_inline void ctrl_note_quiescent(struct task_ctx *task) { task->enq_ts = 0; }

/* One controller period. Returns the new memcached core count. */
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

static int ctrl_timerfn(void *map, int *key, struct bpf_timer *timer) {
  (void)map;
  (void)key;
  ctrl_tick();
  bpf_timer_start(timer, ctrl_period_ns < CTRL_MIN_PERIOD_NS ? CTRL_MIN_PERIOD_NS : ctrl_period_ns,
                  0);
  return 0;
}

/* At attach: configure the controller, start memcached at the floor, start the timer. */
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

#endif