#ifndef ADV_OS_LAB3_STUDENT_LOAD_H
#define ADV_OS_LAB3_STUDENT_LOAD_H
#include "lab3/policy_api.h"

#define SL_LOG2_HL_TICKS 7
#define SL_ACTIVITY_SHIFT_SCALE 16
#define SL_TICKS_PER_HL (1U << SL_LOG2_HL_TICKS)
#define SL_TICKS_MASK ((1U << SL_LOG2_HL_TICKS) - 1)
#define SL_TICK_NS 125000ULL
#define SL_MAX_SCALED (SCHEDULER_POLICY_SCALE << SL_ACTIVITY_SHIFT_SCALE)

struct student_load_state {
  policy_u64 last_ns, run_ns, wait_ns, sleep_ns;
  policy_u32 mode, demand, execution, residual;
};

SCHEDULER_POLICY_INLINE void student_load_init(struct student_load_state *state,
                                               policy_u64 now_ns) {
  state->last_ns = now_ns;
  state->run_ns = state->wait_ns = state->sleep_ns = 0;
  state->mode = SCHEDULER_POLICY_SLEEPING;
  state->demand = state->execution = 0;
  state->residual = 0;
}

SCHEDULER_POLICY_INLINE policy_u64 student_load_update_residual(struct student_load_state *state, policy_u64 elapsed) {
  policy_u64 tot = scheduler_policy_saturating_add(state->residual, elapsed);
  state->residual = tot % SL_TICK_NS;
  return tot / SL_TICK_NS;
}

SCHEDULER_POLICY_INLINE policy_u32 student_load_decay(policy_u32 signal, policy_u64 ticks) {
  policy_u64 c_signal = (policy_u64)signal;
  policy_u64 whole_part = ticks >> SL_LOG2_HL_TICKS;
  policy_u64 rem = ticks & SL_TICKS_MASK; // mask is 127
  policy_u64 d_sig = (whole_part >= 64) ? 0 : c_signal >> whole_part; // ensure shift is well defined

  // Shifted tick threshold array - values computed in Python using:
  // python3 -c "print([round(0.5**(2**t/128) * 65536) for t in range(7)])"
  const policy_u32 magic_arr[SL_LOG2_HL_TICKS] = {
    65182, // 125 microsec, 1 tick
    64830, // 250 microsec, 2 ticks
    64132, // 500 microsec, 4 ticks
    62757, // 1 millisec, 8 ticks
    60097, // 2 millisec, 16 ticks
    55109, // 4 millisec, 32 ticks
    46341  // 8 millisec, 64 ticks
  };

  for (policy_u32 s = 0; s < SL_LOG2_HL_TICKS; ++s) {
    if ((rem >> s) & 1) {
      d_sig = (d_sig * magic_arr[s]) >> SL_ACTIVITY_SHIFT_SCALE; // rshift by 16 as 2^16 * 2^16 = 2^32, may exceed policy_u32 bounds
    }
  }

  return (policy_u32)d_sig;
}

SCHEDULER_POLICY_INLINE void student_load_update(struct student_load_state *state,
                                                 policy_u64 now_ns) {
  policy_u64 elapsed;
  if (now_ns <= state->last_ns)
    return;
  elapsed = now_ns - state->last_ns;
  policy_u64 upd_ticks = student_load_update_residual(state, elapsed);

  switch(state->mode) {
    case SCHEDULER_POLICY_SLEEPING:
      state->sleep_ns = scheduler_policy_saturating_add(state->sleep_ns, elapsed);
      // Sleep: demand decays towards 0, execution towards 0
      state->demand = student_load_decay(state->demand, upd_ticks);
      state->execution = student_load_decay(state->execution, upd_ticks);
      break;
    case SCHEDULER_POLICY_WAITING:
      state->wait_ns = scheduler_policy_saturating_add(state->wait_ns, elapsed);
      // Wait: demand rises towards SL_MAX_SCALED, execution decays towards 0
      state->demand = SL_MAX_SCALED - student_load_decay(SL_MAX_SCALED - state->demand, upd_ticks);
      state->execution = student_load_decay(state->execution, upd_ticks);
      break;
    case SCHEDULER_POLICY_EXECUTING:
      state->run_ns = scheduler_policy_saturating_add(state->run_ns, elapsed);
      // Exec: demand rises towards SL_MAX_SCALED, execution towards SL_MAX_SCALED
      state->demand = SL_MAX_SCALED - student_load_decay(SL_MAX_SCALED - state->demand, upd_ticks);
      state->execution = SL_MAX_SCALED - student_load_decay(SL_MAX_SCALED - state->execution, upd_ticks);
      break;
    default:
      break;
  }

  state->last_ns = now_ns;
}
/* Return zero for an old timestamp without changing any state. */
SCHEDULER_POLICY_INLINE policy_u32 student_load_event(struct student_load_state *state,
                                                      policy_u64 now_ns,
                                                      policy_u32 mode) {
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
  result.demand = state->demand >> SL_ACTIVITY_SHIFT_SCALE;
  result.execution = state->execution >> SL_ACTIVITY_SHIFT_SCALE;
  return result;
}
SCHEDULER_POLICY_INLINE policy_u32
student_load_cpuperf(const struct student_load_state *state,
                     const struct scheduler_policy_observation *observation) {
  (void)state;
  return observation->demand;
}
#endif
