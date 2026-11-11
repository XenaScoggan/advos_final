#ifndef ADV_OS_LAB3_STUDENT_QUEUE_H
#define ADV_OS_LAB3_STUDENT_QUEUE_H
#include "lab3/policy_api.h"

/* Replace these fields as needed; all policy state must fit in 128 bytes. */
struct student_queue_state {
  policy_u64 position;
  policy_u64 wake_credit;
};
SCHEDULER_POLICY_INLINE void
student_queue_init(struct student_queue_state *state, policy_u64 global_vtime) {
  state->position = global_vtime;
  state->wake_credit = 0;
}
SCHEDULER_POLICY_INLINE void
student_queue_account(struct student_queue_state *state, policy_u64 service_ns,
                      policy_u64 charge_ns, policy_u32 weight,
                      policy_u32 still_runnable) {
  /* TODO: apply weight and remember only this blocking run's new discount. */
  policy_u64 adv = (charge_ns * 100 + (weight - 1)) / weight;
  state->position += adv;

  if (!still_runnable && service_ns > charge_ns)
    state->wake_credit =
        ((service_ns - charge_ns) * 100 + (weight - 1)) / weight;
  else
    state->wake_credit = 0;
}
SCHEDULER_POLICY_INLINE void
student_queue_wake(struct student_queue_state *state, policy_u64 global_vtime) {
  /* TODO: carry the saved discount across one wake, then consume it. */
  policy_u64 wake_floor = global_vtime - state->wake_credit;
  if (scheduler_policy_vtime_before(state->position, wake_floor))
    state->position = wake_floor;
  state->wake_credit = 0;
}
SCHEDULER_POLICY_INLINE policy_u64
student_queue_position(const struct student_queue_state *state) {
  return state->position;
}
#endif
