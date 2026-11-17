#ifndef ADV_OS_LAB3_STUDENT_LOAD_H
#define ADV_OS_LAB3_STUDENT_LOAD_H
#include "lab3/policy_api.h"

/* Aggregate policy state for load tracking (within 128 bytes total).
 * demand_scaled and execution_scaled are multiplied by 1024 to prevent
 * truncation during frequent micro-intervals. */
struct student_load_state {
  policy_u64 last_ns;
  policy_u64 run_ns;
  policy_u64 wait_ns;
  policy_u64 sleep_ns;
  policy_u32 mode;
  policy_u64 demand_scaled;
  policy_u64 execution_scaled;
};

/**
 * @brief Initializes the load state of a new task.
 *
 * Resets the cumulative time counters, sets the initial state
 * to the sleeping state (SCHEDULER_POLICY_SLEEPING), initializes the
 * demand and execution estimators to 0, and sets the initial time reference point.
 *
 * @param state Pointer to the task's load state structure.
 * @param now_ns Initial timestamp in nanoseconds (sets the start of the accounting clock).
 */
SCHEDULER_POLICY_INLINE void student_load_init(struct student_load_state *state,
                                               policy_u64 now_ns) {
  state->last_ns = now_ns;
  state->run_ns = state->wait_ns = state->sleep_ns = 0;
  state->mode = SCHEDULER_POLICY_SLEEPING;
  state->demand_scaled = state->execution_scaled = 0;
}

/**
 * @brief Updates the task's load status up to the current timestamp (now_ns).
 *
 * This function performs two fundamental tasks:
 * 1. Accurate accounting: Adds the time elapsed since the last event to the
 *    appropriate cumulative counter (run_ns, wait_ns, or sleep_ns) depending on
 *    the task’s previous mode, applying a saturating addition to prevent
 *    any 64-bit overflow.
 * 2. Smoothing of demand and execution: Updates the estimators (on a
 *    scale from 0 to 1024) via exponential smoothing using integer arithmetic over a
 *    fixed time window (16 ms), ensuring good responsiveness to phase changes
 *    while preserving history during brief interruptions.
 *
 * @param state Pointer to the task’s load state structure.
 * @param now_ns Current timestamp in nanoseconds (monotonic).
 */
SCHEDULER_POLICY_INLINE void student_load_update(struct student_load_state *state,
                                                 policy_u64 now_ns) {
  policy_u64 elapsed;
  if (now_ns <= state->last_ns)
    return;
  elapsed = now_ns - state->last_ns;

  /* 1. Add elapsed to exactly one cumulative counter using the old mode, with saturating add. */
  switch (state->mode)
  {
    case SCHEDULER_POLICY_EXECUTING:
      state->run_ns = scheduler_policy_saturating_add(state->run_ns, elapsed);
      break;
  
    case SCHEDULER_POLICY_WAITING:
      state->wait_ns = scheduler_policy_saturating_add(state->wait_ns, elapsed);
      break;
    
    case SCHEDULER_POLICY_SLEEPING:
    default:
      state->sleep_ns = scheduler_policy_saturating_add(state->sleep_ns, elapsed);
      break;
  }

  const policy_u64 memory_ns = 16000000L; /* 16-ms smoothing window */
  policy_u64 eff_elapsed = elapsed > memory_ns ? memory_ns : elapsed;

  policy_u32 target_demand = (state->mode == SCHEDULER_POLICY_EXECUTING ||
                              state->mode == SCHEDULER_POLICY_WAITING) ? SCHEDULER_POLICY_SCALE : 0U;
  policy_u32 target_execution = (state->mode == SCHEDULER_POLICY_EXECUTING) ? SCHEDULER_POLICY_SCALE : 0U;
  
  policy_u64 target_d_scaled = target_demand * SCHEDULER_POLICY_SCALE;
  policy_u64 target_e_scaled = target_execution * SCHEDULER_POLICY_SCALE;

  policy_u64 old_d = (policy_u64)state->demand_scaled;
  policy_u64 old_e = (policy_u64)state->execution_scaled;

  /* Calculating the exponential moving average (EWMA) using integer arithmetic */
  policy_u64 new_d = (old_d * (memory_ns - eff_elapsed) + (policy_u64)target_d_scaled * eff_elapsed) / memory_ns;
  policy_u64 new_e = (old_e * (memory_ns - eff_elapsed) + (policy_u64)target_e_scaled * eff_elapsed) / memory_ns;

  const policy_u64 scaled = (policy_u64)SCHEDULER_POLICY_SCALE * (policy_u64)SCHEDULER_POLICY_SCALE;

  if (new_d > scaled) new_d = scaled;
  if (new_e > scaled) new_e = scaled;

  state->demand_scaled = new_d;
  state->execution_scaled = new_e;

  state->last_ns = now_ns;
}

/**
 * @brief Processes a new lifecycle event (mode change).
 *
 * Validates that the current timestamp is greater than or equal to the last reference point.
 * If the timestamp is older (stale), no state is modified and the function
 * returns 0. Otherwise, it updates the history up to the new timestamp and
 * applies the task’s new mode.
 *
 * @param state Pointer to the load state structure.
 * @param now_ns Current event timestamp in nanoseconds.
 * @param mode New task mode (sleeping, waiting, executing).
 * @return policy_u32 1 if the event is accepted, 0 if it is rejected (timestamp is earlier).
 */
SCHEDULER_POLICY_INLINE policy_u32 student_load_event(struct student_load_state *state,
                                                      policy_u64 now_ns,
                                                      policy_u32 mode) {
  if (now_ns < state->last_ns)
    return 0;
  student_load_update(state, now_ns);
  state->mode = mode;
  return 1;
}

/**
 * @brief Updates the load up to the current timestamp and returns the current observation.
 *
 * Updates the accounting for the elapsed interval and returns all of the task's
 * activity metrics (cumulative run, wait, and sleep times, as well as
 * the smoothed demand and execution estimators).
 *
 * @param state Pointer to the load state structure.
 * @param now_ns Current observation timestamp in nanoseconds.
 * @return struct scheduler_policy_observation The current metrics and estimators.
 */
SCHEDULER_POLICY_INLINE struct scheduler_policy_observation
student_load_observe(struct student_load_state *state, policy_u64 now_ns) {
  struct scheduler_policy_observation result;
  student_load_update(state, now_ns);
  
  /* Convert internal values to the public scale (0..1024) with rounding */
  result.run_ns = state->run_ns;
  result.wait_ns = state->wait_ns;
  result.sleep_ns = state->sleep_ns;
  result.demand = (policy_u32)((state->demand_scaled + 512ULL) / 1024ULL);
  result.execution = (policy_u32)((state->execution_scaled + 512ULL) / 1024ULL);

  if (result.demand > 1024U) result.demand = 1024U;
  if (result.execution > 1024U) result.execution = 1024U;

  return result;
}

/**
 * @brief Generates an advisory performance request for the current CPU (cpuperf).
 *
 * Queries the task's state and observation to formulate a performance request
 * (ranging from 0 to 1024) relative to the current CPU's maximum performance level.
 *
 * @param state Constant pointer to the load state (not modified here).
 * @param observation Constant pointer to the task’s recent observation.
 * @return policy_u32 The performance request (based on the task’s estimated demand).
 */
SCHEDULER_POLICY_INLINE policy_u32
student_load_cpuperf(const struct student_load_state *state,
                     const struct scheduler_policy_observation *observation) {
  (void)state;
  return observation->demand;
}

#endif