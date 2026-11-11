#ifndef ADV_OS_LAB3_STUDENT_LOAD_H
#define ADV_OS_LAB3_STUDENT_LOAD_H
#include "lab3/policy_api.h"
/* You may replace these fields; aggregate policy state is limited to 128 B. */
struct student_load_state {
  policy_u64 last_ns, run_ns, wait_ns, sleep_ns;
  policy_u32 mode, demand, execution;
  policy_u32 curr_wait, curr_run, curr_sleep;
};

#define PERIOD 1024000U // 1024us
#define EWMA_SCALE 10000U
#define EWMA_DECAY 9659U // 0.9659^20 ~= 0.5: 20.48ms half life
#define EWMA_NEW (EWMA_SCALE - EWMA_DECAY)

SCHEDULER_POLICY_INLINE policy_u32 ewma_update(policy_u32 old,
                                               policy_u64 interval_ns) {
  // estimates interval's util on 0–1024 scale
  policy_u64 sample = interval_ns * 1024U / PERIOD;

  return (policy_u32)(((policy_u64)old * EWMA_DECAY + sample * EWMA_NEW) /
                      EWMA_SCALE);
}

SCHEDULER_POLICY_INLINE void student_load_init(struct student_load_state *state,
                                               policy_u64 now_ns) {
  state->last_ns = now_ns;
  state->run_ns = state->wait_ns = state->sleep_ns = 0;
  state->mode = SCHEDULER_POLICY_SLEEPING;
  state->demand = state->execution = 0;
}

SCHEDULER_POLICY_INLINE void
student_load_update(struct student_load_state *state, policy_u64 now_ns) {
  policy_u64 elapsed;
  if (now_ns <= state->last_ns)
    return;
  elapsed = now_ns - state->last_ns;
  /* TODO: add elapsed to exactly one cumulative counter, using the old mode.
   * Keep the counters correct even when a gap is too large for filter
   * arithmetic. */
  if (state->mode == SCHEDULER_POLICY_SLEEPING) {
    state->sleep_ns += elapsed;
  } else if (state->mode == SCHEDULER_POLICY_WAITING) {
    state->wait_ns += elapsed;
  } else if (state->mode == SCHEDULER_POLICY_EXECUTING) {
    state->run_ns += elapsed;
  }

  /* TODO: account for runnable waiting and smooth both estimates over time.
   * This fallback only describes the preceding interval's execution state. */
  // state->demand = state->mode == SCHEDULER_POLICY_EXECUTING ? 1024U : 0U;
  // state->execution = state->demand;

  // only care window of 64ms (longer than that is insignificant)
  for (int i = 0; i < 64; i++) {
    policy_u64 need =
        PERIOD - (state->curr_wait + state->curr_run + state->curr_sleep);
    policy_u64 take = elapsed < need ? elapsed : need;
    elapsed -= take;

    if (state->mode == SCHEDULER_POLICY_WAITING)
      state->curr_wait += take;
    if (state->mode == SCHEDULER_POLICY_EXECUTING)
      state->curr_run += take;
    if (state->mode == SCHEDULER_POLICY_SLEEPING)
      state->curr_sleep += take;

    if (state->curr_wait + state->curr_run + state->curr_sleep < PERIOD)
      break;

    policy_u64 runnable_ns = state->curr_run + state->curr_wait;
    state->demand = ewma_update(state->demand, runnable_ns);
    state->execution = ewma_update(state->execution, state->curr_run);

    state->curr_wait = 0;
    state->curr_run = 0;
    state->curr_sleep = 0;
    if (elapsed == 0)
      break;
  }

  state->last_ns = now_ns;
}
/* Return zero for an old timestamp without changing any state. */
SCHEDULER_POLICY_INLINE policy_u32 student_load_event(
    struct student_load_state *state, policy_u64 now_ns, policy_u32 mode) {
  if (now_ns < state->last_ns)
    return 0;
  student_load_update(state, now_ns);
  state->mode = mode;
  return 1;
}
SCHEDULER_POLICY_INLINE struct scheduler_policy_observation
student_load_observe(struct student_load_state *state, policy_u64 now_ns) {
  struct scheduler_policy_observation result;
  student_load_update(state, now_ns);
  result.run_ns = state->run_ns;
  result.wait_ns = state->wait_ns;
  result.sleep_ns = state->sleep_ns;
  result.demand = state->demand;
  result.execution = state->execution;
  return result;
}
SCHEDULER_POLICY_INLINE policy_u32
student_load_cpuperf(const struct student_load_state *state,
                     const struct scheduler_policy_observation *observation) {
  (void)state;
  return observation->demand;
}
#endif
