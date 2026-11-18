#ifndef ADV_OS_LAB3_STUDENT_QUEUE_H
#define ADV_OS_LAB3_STUDENT_QUEUE_H
#include "lab3/policy_api.h"

/* Replace these fields as needed; all policy state must fit in 128 bytes. */
struct student_queue_state {
  policy_u64 position;
  policy_u64 pending_credit;
};

SCHEDULER_POLICY_INLINE void student_queue_init(struct student_queue_state *state,
                                                policy_u64 global_vtime) {
  state->position = global_vtime;
  state->pending_credit = 0ULL;
}

SCHEDULER_POLICY_INLINE void
student_queue_account(struct student_queue_state *state, policy_u64 service_ns,
                      policy_u64 charge_ns, policy_u32 weight,
                      policy_u32 still_runnable) {
  if (weight == 0)
  {
    weight = 1;
  }

  policy_u64 vtime_advance = (charge_ns * 100ULL + (policy_u64)weight - 1ULL) / (policy_u64)weight; /* ceil(service_charge * 100 / task_weight)*/
  state->position += vtime_advance;

  if (still_runnable == 0)
  {
     policy_u64 discount_ns = (service_ns > charge_ns) ? (service_ns - charge_ns) : 0ULL;
     state->pending_credit = (discount_ns * 100ULL + (policy_u64)weight - 1ULL) / (policy_u64)weight;
  }
  else
  {
    state->pending_credit = 0ULL;
  }
  
}

SCHEDULER_POLICY_INLINE void student_queue_wake(struct student_queue_state *state,
                                                policy_u64 global_vtime) {
  policy_u64 wake_floor =  global_vtime - state->pending_credit;

  if (scheduler_policy_vtime_before(state->position, wake_floor))
  {
    state->position = wake_floor;
  }
  
  state->pending_credit = 0ULL;
}

SCHEDULER_POLICY_INLINE policy_u64
student_queue_position(const struct student_queue_state *state) {
  return state->position;
}
#endif