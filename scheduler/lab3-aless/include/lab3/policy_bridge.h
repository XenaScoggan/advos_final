#ifndef ADV_OS_LAB3_POLICY_BRIDGE_H
#define ADV_OS_LAB3_POLICY_BRIDGE_H
/* Supplied adapter: both the simulator and sched_ext call these functions. */
#include "../load.h"
#include "../placement.h"
#include "../service.h"
#include "../queue.h"
struct scheduler_policy_state {
  struct student_load_state load;
  struct student_service_state service;
  struct student_queue_state queue;
};
SCHEDULER_POLICY_INLINE void scheduler_policy_init(struct scheduler_policy_state *state,
                                                   policy_u64 now_ns) {
  /* Queue initialization is separate: its origin is virtual time, not now_ns. */
  student_load_init(&state->load, now_ns);
  student_service_init(&state->service);
}
SCHEDULER_POLICY_INLINE void
scheduler_policy_runnable(struct scheduler_policy_state *state, policy_u64 now_ns) {
  student_load_event(&state->load, now_ns, SCHEDULER_POLICY_WAITING);
}
SCHEDULER_POLICY_INLINE void
scheduler_policy_quiescent(struct scheduler_policy_state *state, policy_u64 now_ns) {
  student_load_event(&state->load, now_ns, SCHEDULER_POLICY_SLEEPING);
}
SCHEDULER_POLICY_INLINE struct scheduler_policy_observation
scheduler_policy_observe(struct scheduler_policy_state *state, policy_u64 now_ns) {
  return student_load_observe(&state->load, now_ns);
}
SCHEDULER_POLICY_INLINE policy_u32
scheduler_policy_load(struct scheduler_policy_state *state, policy_u64 now_ns) {
  return scheduler_policy_observe(state, now_ns).demand;
}
SCHEDULER_POLICY_INLINE struct scheduler_policy_running_action
scheduler_policy_running(struct scheduler_policy_state *state, policy_u64 now_ns) {
  struct scheduler_policy_running_action action;
  struct scheduler_policy_observation observation;
  student_load_event(&state->load, now_ns, SCHEDULER_POLICY_EXECUTING);
  observation = student_load_observe(&state->load, now_ns);
  action.cpuperf = student_load_cpuperf(&state->load, &observation);
  return action;
}
SCHEDULER_POLICY_INLINE struct scheduler_policy_stopping_action
scheduler_policy_stopping(struct scheduler_policy_state *state, policy_u64 now_ns,
                          policy_u64 service_ns, policy_u32 still_runnable) {
  struct scheduler_policy_stopping_action action = {0, 0};
  struct scheduler_policy_observation observation;
  /* Stale events must not spend or repay service credit either. */
  if (!student_load_event(&state->load, now_ns,
                          still_runnable ? SCHEDULER_POLICY_WAITING
                                         : SCHEDULER_POLICY_SLEEPING))
    return action;
  observation = student_load_observe(&state->load, now_ns);
  action.accepted = 1;
  action.service_charge_ns =
      student_service_charge(&state->service, &observation, service_ns, still_runnable);
  return action;
}
SCHEDULER_POLICY_INLINE policy_s32
scheduler_policy_select_cpu(struct scheduler_policy_state *state,
                            const struct scheduler_policy_placement *placement) {
  struct scheduler_policy_observation observation =
      student_load_observe(&state->load, placement->now_ns);
  return student_placement_select(&observation, placement);
}
#endif
