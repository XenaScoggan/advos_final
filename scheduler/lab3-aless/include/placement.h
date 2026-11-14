#ifndef ADV_OS_LAB3_STUDENT_PLACEMENT_H
#define ADV_OS_LAB3_STUDENT_PLACEMENT_H
#include "lab3/policy_api.h"

typedef struct {
  policy_s32 greatest_capacity_cpu_id;
  policy_s32 minimum_pressure_cpu_id;
  policy_u32 minimum_pressure_val;
} scheduler_placement_scan_res_t;

SCHEDULER_POLICY_INLINE scheduler_placement_scan_res_t
student_placement_get_optimal_values(policy_u64 mask,
                                    policy_u32 nr_cpus,
                                    const struct scheduler_policy_cpu *cpus) {

  policy_u32 idx;
  policy_s32 best_capacity_cpu_id = SCHEDULER_POLICY_NO_CPU;
  policy_s32 best_pressure_cpu_id = SCHEDULER_POLICY_NO_CPU;
  policy_u32 best_capacity_value = 0;
  policy_u32 best_pressure_value = ~(policy_u32)0; // max value
  policy_u32 curr_pressure_value = 0;
  struct scheduler_policy_cpu curr_cpu;

  SCHEDULER_POLICY_FOR_EACH_CPU(idx) {
    curr_cpu = cpus[idx];
    if (idx < nr_cpus && ((mask >> idx) & 1)) {
      if (curr_cpu.idle) {
        if (curr_cpu.capacity > best_capacity_value) {
          best_capacity_value = curr_cpu.capacity;
          best_capacity_cpu_id = idx;
        }
      } else {
        curr_pressure_value = (curr_cpu.load * 1024) / curr_cpu.capacity;
        if (curr_pressure_value < best_pressure_value) {
          best_pressure_value = curr_pressure_value;
          best_pressure_cpu_id = idx;
        }
      }
    }
    
  }
  scheduler_placement_scan_res_t res = {best_capacity_cpu_id, best_pressure_cpu_id, best_pressure_value};
  return res;
}

SCHEDULER_POLICY_INLINE policy_s32
student_placement_select(const struct scheduler_policy_observation *observation,
                         const struct scheduler_policy_placement *placement) {

  scheduler_placement_scan_res_t res = student_placement_get_optimal_values(placement->allowed_mask,
                                                                            placement->nr_cpus,
                                                                            placement->cpus);
  policy_s32 gc_cpu_id = res.greatest_capacity_cpu_id;
  policy_s32 mp_cpu_id = res.minimum_pressure_cpu_id;
  policy_s32 p_cpu_id = placement->prev_cpu;

  struct scheduler_policy_cpu p_cpu = {0, 0, 0};
  policy_u32 p_cpu_exists = 0;
  if (p_cpu_id > SCHEDULER_POLICY_NO_CPU && (policy_u32)p_cpu_id < SCHEDULER_POLICY_MAX_CPUS
      && (policy_u32)p_cpu_id < placement->nr_cpus) {
    p_cpu_exists = 1;
    p_cpu = placement->cpus[p_cpu_id];
  }
  policy_u32 p_cpu_allowed = (p_cpu_exists && ((placement->allowed_mask >> p_cpu_id) & 1));

  if (gc_cpu_id > SCHEDULER_POLICY_NO_CPU && (policy_u32)gc_cpu_id < SCHEDULER_POLICY_MAX_CPUS
      && (policy_u32)gc_cpu_id < placement->nr_cpus) {
    struct scheduler_policy_cpu gc_cpu = placement->cpus[gc_cpu_id];
    if (gc_cpu.capacity >= observation->demand) {
      if (p_cpu_allowed && p_cpu.idle && p_cpu.capacity >= observation->demand) return p_cpu_id;
      return gc_cpu_id;
    } else {
      if (p_cpu_allowed && p_cpu.idle && (gc_cpu.capacity == p_cpu.capacity)) return p_cpu_id;
      return gc_cpu_id;
    }
  } else {
    policy_u32 mp_cpu_pressure = res.minimum_pressure_val;
    if (p_cpu_allowed) {
      policy_u32 p_cpu_pressure = (p_cpu.load * 1024) / p_cpu.capacity;
      if (p_cpu_pressure <= mp_cpu_pressure + 128) return p_cpu_id;
    }
    return mp_cpu_id;
  }
}
#endif
