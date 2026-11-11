#ifndef ADV_OS_LAB3_STUDENT_PLACEMENT_H
#define ADV_OS_LAB3_STUDENT_PLACEMENT_H
#include "lab3/policy_api.h"

#define CPU_MAX_PRESSURE (4294967295U)

SCHEDULER_POLICY_INLINE policy_s32
student_placement_select(const struct scheduler_policy_observation *observation,
                         const struct scheduler_policy_placement *placement) {
  policy_u32 cpu;
  policy_u32 selected_cpu = SCHEDULER_POLICY_MAX_CPUS;
  policy_u32 most_capa_cpu = SCHEDULER_POLICY_MAX_CPUS, most_capa = 0;
  /* TODO: account for idle capacity, pressure, and locality within affinity. */
  SCHEDULER_POLICY_FOR_EACH_CPU(cpu) {
    if (cpu >= placement->nr_cpus)
      break;
    if (placement->allowed_mask & ((policy_u64)1 << cpu)) {

      if (placement->cpus[cpu].idle) {
        // IDLE CPUs
        policy_u32 capacity = placement->cpus[cpu].capacity;
        if (capacity >= observation->demand) {
          // CAPA >= DEMAND
          if (cpu == (policy_u32)placement->prev_cpu) {
            selected_cpu = cpu;
            break;
          }
          selected_cpu = cpu;
        } else if (capacity > most_capa ||
                   (capacity == most_capa &&
                    cpu == (policy_u32)placement->prev_cpu)) {
          // HIGHEST CAPA < DEMAND
          most_capa_cpu = cpu;
          most_capa = capacity;
        }
      }
    }
  }

  if (selected_cpu != SCHEDULER_POLICY_MAX_CPUS)
    return selected_cpu;

  if (most_capa_cpu != SCHEDULER_POLICY_MAX_CPUS)
    return most_capa_cpu;

  // min_pressure needs to be CPU_MAX_PRESSURE since
  // "A load of 512 on a capacity-256 CPU has pressure 2048"
  policy_u32 min_pressure = CPU_MAX_PRESSURE, prev_pressure = CPU_MAX_PRESSURE;
  SCHEDULER_POLICY_FOR_EACH_CPU(cpu) {
    if (cpu >= placement->nr_cpus)
      break;
    if (placement->allowed_mask & ((policy_u64)1 << cpu)) {
      policy_u32 pressure =
          (placement->cpus[cpu].load * 1024 / placement->cpus[cpu].capacity);
      if (pressure <= min_pressure) {
        min_pressure = pressure;
        selected_cpu = cpu;
      }
      if (cpu == (policy_u32)placement->prev_cpu)
        prev_pressure = pressure;
    }
  }

  // prev_pressure can be <128, so prev_pressure - 128 wraps
  // Sol: move 128 to other side of comparison
  if (prev_pressure <= min_pressure + 128) {
    selected_cpu = (policy_u32)placement->prev_cpu;
  }

  return selected_cpu;
}
#endif
