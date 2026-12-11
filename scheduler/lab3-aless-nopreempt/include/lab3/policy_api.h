#ifndef ADV_OS_LAB3_POLICY_API_H
#define ADV_OS_LAB3_POLICY_API_H
#define SCHEDULER_POLICY_SCALE 1024U
#define SCHEDULER_POLICY_STATE_MAX_BYTES 128U
#define SCHEDULER_POLICY_MAX_CPUS 64U
#define SCHEDULER_POLICY_MAX_SERVICE_NS 1000000000ULL
#define SCHEDULER_POLICY_MAX_ADVANTAGE_NS 2000000ULL
#define SCHEDULER_POLICY_NO_CPU (-1)
#ifdef SCHEDULER_POLICY_BPF
typedef u64 policy_u64;
typedef u32 policy_u32;
typedef s32 policy_s32;
#define SCHEDULER_POLICY_INLINE static __always_inline
/* An open-coded numeric iterator avoids verifier path growth for CPU scans. */
#define SCHEDULER_POLICY_FOR_EACH_CPU(cpu) \
  bpf_for(cpu, 0, SCHEDULER_POLICY_MAX_CPUS) \
    if ((policy_u32)(cpu) < SCHEDULER_POLICY_MAX_CPUS)
#else
#include <stdint.h>
typedef uint64_t policy_u64;
typedef uint32_t policy_u32;
typedef int32_t policy_s32;
#define SCHEDULER_POLICY_INLINE static inline __attribute__((always_inline))
#define SCHEDULER_POLICY_FOR_EACH_CPU(cpu) \
  for ((cpu) = 0; (cpu) < SCHEDULER_POLICY_MAX_CPUS; ++(cpu))
#endif

enum scheduler_policy_mode {
  SCHEDULER_POLICY_SLEEPING = 0,
  SCHEDULER_POLICY_WAITING = 1,
  SCHEDULER_POLICY_EXECUTING = 2,
};
struct scheduler_policy_observation {
  policy_u64 run_ns, wait_ns, sleep_ns;
  policy_u32 demand, execution;
};
struct scheduler_policy_running_action {
  policy_u32 cpuperf;
};
struct scheduler_policy_stopping_action {
  policy_u64 service_charge_ns;
  policy_u32 accepted;
};
struct scheduler_policy_cpu {
  policy_u32 capacity, load, idle;
};
struct scheduler_policy_placement {
  policy_u64 now_ns, allowed_mask;
  policy_u32 nr_cpus;
  policy_s32 prev_cpu;
  struct scheduler_policy_cpu cpus[SCHEDULER_POLICY_MAX_CPUS];
};
SCHEDULER_POLICY_INLINE policy_u64 scheduler_policy_saturating_add(policy_u64 a,
                                                                   policy_u64 b) {
  policy_u64 maximum = ~(policy_u64)0;
  return b > maximum - a ? maximum : a + b;
}
/* Capacity-normalized service; caller supplies runtime <= 1 second. */
SCHEDULER_POLICY_INLINE policy_u64 scheduler_policy_service(policy_u64 runtime_ns,
                                                            policy_u32 capacity) {
  return runtime_ns * capacity / SCHEDULER_POLICY_SCALE;
}
/* Compare modular queue positions less than half the counter range apart.
 * This helper is not for elapsed-time timestamps or accumulated durations. */
SCHEDULER_POLICY_INLINE policy_u32
scheduler_policy_vtime_before(policy_u64 a, policy_u64 b) {
  return (policy_u32)((a - b) >> 63);
}
#endif
