#ifndef ADV_OS_LAB3_STUDENT_SERVICE_H
#define ADV_OS_LAB3_STUDENT_SERVICE_H
#include "lab3/policy_api.h"

struct student_service_state {
  policy_u64 advantage_ns;
};

SCHEDULER_POLICY_INLINE void student_service_init(struct student_service_state *state) {
  state->advantage_ns = 0;
}

/**
 * @brief Computes the service charge billed to a task and updates its
 *        latency-advantage balance.
 *
 * The balance @c state->advantage_ns (cumulative service minus cumulative
 * charges) persists across sleeps and never exceeds
 * @c SCHEDULER_POLICY_MAX_ADVANTAGE_NS (2 ms). Weights are not applied here.
 *
 * - Zero service: returns 0.
 * - Task blocks: charged ceil(service / 2). The discount is clamped to the
 *   remaining room under the cap and added to the balance. A half discount
 *   spreads the 2 ms budget over more bursts than the maximum 3/4 discount.
 * - Task stays runnable: charged service + min(service, balance), and the
 *   balance is reduced by that extra amount (repayment).
 *
 * @param state          Persistent service state (updated by this call).
 * @param observation    Load observation at the stop (unused).
 * @param service_ns     Capacity-normalized service in nanoseconds.
 * @param still_runnable Zero if the task blocks, nonzero if it stays runnable.
 * @return The charge in nanoseconds: 0 for zero service, otherwise within
 *         [ceil(service / 4), 4 * service].
 */
SCHEDULER_POLICY_INLINE policy_u64
student_service_charge(struct student_service_state* state,
                       const struct scheduler_policy_observation* observation,
                       policy_u64 service_ns, policy_u32 still_runnable) {
  
  (void)observation;

  if(service_ns == 0)
    return 0ULL;
  
  const policy_u64 max_charge = service_ns * 4ULL;

  if (still_runnable == 0)
  {
    policy_u64 discount = service_ns / 2ULL;
    policy_u64 room = SCHEDULER_POLICY_MAX_ADVANTAGE_NS - state->advantage_ns;
    if(discount > room)
      discount = room;
    state->advantage_ns += discount;
    return service_ns - discount;
  }
  
  policy_u64 repay = state->advantage_ns < service_ns ? state->advantage_ns : service_ns;
  state->advantage_ns -= repay;
  policy_u64 charge = service_ns + repay;
  return charge > max_charge ? max_charge : charge;
}

#endif