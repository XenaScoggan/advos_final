#ifndef ADV_OS_LAB3_STUDENT_QUEUE_H
#define ADV_OS_LAB3_STUDENT_QUEUE_H
#include "lab3/policy_api.h"

/* Replace these fields as needed; all policy state must fit in 128 bytes. */
struct student_queue_state {
  policy_u64 position;
  policy_u64 wake_creds;
};

SCHEDULER_POLICY_INLINE void student_queue_init(struct student_queue_state *state,
                                                policy_u64 global_vtime) {
  state->position = global_vtime;
  state->wake_creds = 0;
}

SCHEDULER_POLICY_INLINE void
student_queue_account(struct student_queue_state *state, policy_u64 service_ns,
                      policy_u64 charge_ns, policy_u32 weight,
                      policy_u32 still_runnable) {
  /* TODO: apply weight and remember only this blocking run's new discount. */
  // compute ceil(charge_ns*100 / weight) without ceil() function
  state->position += ((charge_ns * 100) / weight) + ((charge_ns * 100) % weight != 0);
  if (!still_runnable) {
    policy_u64 debt = (service_ns < charge_ns) ? 0 : (service_ns - charge_ns);
    // ceil trick again for ceil(debt * 100 / weight)
    state->wake_creds = ((debt * 100) / weight) + ((debt * 100) % weight != 0);
  } else {
    state->wake_creds = 0;
  }
}

SCHEDULER_POLICY_INLINE void student_queue_wake(struct student_queue_state *state,
                                                policy_u64 global_vtime) {
  /* TODO: carry the saved discount across one wake, then consume it. */
  policy_u64 floor = global_vtime - state->wake_creds;
  if (scheduler_policy_vtime_before(state->position, floor))
    state->position = floor;
  state->wake_creds = 0;
} 

SCHEDULER_POLICY_INLINE policy_u64
student_queue_position(const struct student_queue_state *state) {
  return state->position;
}

#endif
