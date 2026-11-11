#ifndef ADV_OS_LAB3_STUDENT_SERVICE_H
#define ADV_OS_LAB3_STUDENT_SERVICE_H
#include "lab3/policy_api.h"
struct student_service_state {
  policy_u64 reserved;
  policy_u64 cum_service;
  policy_u64 cum_charge;
};
SCHEDULER_POLICY_INLINE void
student_service_init(struct student_service_state *state) {
  state->reserved = 0;
}
// service = lag?
SCHEDULER_POLICY_INLINE policy_u64
student_service_charge(struct student_service_state *state,
                       const struct scheduler_policy_observation *observation,
                       policy_u64 service_ns, policy_u32 still_runnable) {
  // service_ns = how much normalized work this slice just did
  policy_u64 owed = state->cum_service > state->cum_charge
                        ? state->cum_service - state->cum_charge
                        : 0;
  policy_u64 charge;

  // still_runnable = 1: task still runnable after this (sustained work, earlier
  // discount has to be paid back by charging > service_ns)
  if (still_runnable) {
    charge = owed > 0 ? service_ns * 2 : service_ns;
  } else {
    // still_runnable = 0: task blocks (a short run
    // that blocks = latency-sensitive, charge < service_ns so task can
    // run again sooner)
    charge = service_ns / 2;
  }
  (void)observation;

  policy_u64 min_charge = 0;
  if (owed + service_ns > 2000000U) {
    min_charge = owed + service_ns - 2000000U;
  }
  if (charge < min_charge)
    charge = min_charge;

  /* TODO: give short bursts a bounded advantage and recover it under load. */
  // how much of that work to count against the task in the queue
  state->cum_service += service_ns;
  state->cum_charge += charge;
  return charge;
}
#endif
