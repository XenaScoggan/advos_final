#ifndef ADV_OS_LAB3_STUDENT_SERVICE_H
#define ADV_OS_LAB3_STUDENT_SERVICE_H
#include "lab3/policy_api.h"
struct student_service_state {
  policy_u64 debt;
};
SCHEDULER_POLICY_INLINE void student_service_init(struct student_service_state *state) {
  state->debt = 0;
}
SCHEDULER_POLICY_INLINE policy_u64
student_service_charge(struct student_service_state *state,
                       const struct scheduler_policy_observation *observation,
                       policy_u64 service_ns, policy_u32 still_runnable) {

  if (service_ns == 0) return 0;
  
  if (still_runnable) {
    // compute ceil(service_ns/8)
    policy_u64 ceil_eighth = (service_ns / 8) + (service_ns % 8 != 0);
    // compute min(ceil(s/8), current_debt)
    policy_u64 extra = (ceil_eighth < state->debt) ? ceil_eighth : state->debt;
    state->debt -= extra;
    return service_ns + extra;
  } else {
    policy_u64 ceil_fourth = (service_ns / 4) + (service_ns % 4 != 0);
    policy_u64 service_subbed_quarter = service_ns - ceil_fourth;
    policy_u64 max_adv_subbed_debt = SCHEDULER_POLICY_MAX_ADVANTAGE_NS - state->debt;
    policy_u64 max_discount = (service_subbed_quarter < max_adv_subbed_debt) ? service_subbed_quarter : max_adv_subbed_debt;
    policy_u64 discount_num = max_discount * (SCHEDULER_POLICY_SCALE - observation->demand);
    policy_u64 discount = discount_num / SCHEDULER_POLICY_SCALE;
    state->debt += discount;
    return service_ns - discount;
  }
}
#endif
