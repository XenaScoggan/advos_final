#ifndef ADV_OS_LAB3_STUDENT_PLACEMENT_H
#define ADV_OS_LAB3_STUDENT_PLACEMENT_H
#include "lab3/policy_api.h"


/**
 * @brief Selects an authorized CPU for task execution according to the placement policy.
 *
 * Applies the selection rules in order of priority:
 * 
 * 1. If an authorized CPU is idle with a capacity >= demand, select from this group,
 *    retaining the previous CPU if it belongs to this group.
 * 
 * 2. Otherwise, if there are idle authorized CPUs, select the one with the highest capacity,
 *    while retaining the previous CPU if it shares that highest capacity.
 * 
 * 3. If all authorized CPUs are busy, the normalized load
 *    (load * 1024 / capacity) is calculated, and the CPU with the lowest load is selected,
 *    or the previous CPU is retained if its load exceeds the minimum by no more than 128.
 *
 * @param observation Current observation of the task (includes, among other things, the estimated demand).
 * @param placement Placement snapshot containing the state of all CPUs and affinity.
 * @return policy_s32 The index of the selected CPU, or SCHEDULER_POLICY_NO_CPU if none is available.
 */
SCHEDULER_POLICY_INLINE policy_s32
student_placement_select(const struct scheduler_policy_observation *observation,
                         const struct scheduler_policy_placement *placement) {
  
  policy_u32 cpu;
  policy_u32 demand = observation->demand;

  policy_s32 best_r1 = -1;
  int has_r1 = 0;

  policy_s32 best_r2 = -1;
  policy_u32 max_cap_r2 = 0;
  int has_r2 = 0;

  policy_s32 best_r3 = -1;
  policy_u64 min_pressure = (policy_u64)-1; /* Becase -1 = 0xFF_FF_FF_FF_FF_FF_FF_FF (with 64-bits integers) and since it is unsigned it gives the biggest possible value */
  int has_r3 = 0;

  policy_u64 prev_pressure = (policy_u64)-1;
  int prev_is_busy = 0;

  /* Safely traverse all CPUs using the BPF-compatible iterator */
  SCHEDULER_POLICY_FOR_EACH_CPU(cpu) {
      if(cpu >= placement->nr_cpus)
        continue;
      
      if(!(placement->allowed_mask & ((policy_u64)1 << cpu)))
        continue;
      
      const struct scheduler_policy_cpu* c = &placement->cpus[cpu];

      if (c->idle)
      {
        /* Rule 1 : Idle CPU with capacity >= demand */
        if (c->capacity >= demand)
        {
          if (!has_r1)
          {
            best_r1 = (policy_s32)cpu;
            has_r1 = 1;
          }
          else
          {
            /* Retain or prefer previous CPU if it belongs to this group */
            if ((policy_s32)cpu == placement->prev_cpu)
            {
              best_r1 = (policy_s32)cpu;
            }
            
          }
        }
        
        /* Rule 2: Find the idle CPU with the highest capacity */
        if (!has_r2 || c->capacity > max_cap_r2)
        {
          max_cap_r2 = c->capacity;
          best_r2 = (policy_s32)cpu;
          has_r2 = 1;
        }
        else if(c->capacity == max_cap_r2)
        {
          if ((policy_s32)cpu == placement->prev_cpu)
          {
            best_r2 = (policy_s32)cpu;
          }
          
        }
      }
      else
      {
        /* Rule 3: All CPUs are busy - Calculation of normalized pressure */
        policy_u64 capacity = c->capacity ? (policy_u64)c->capacity : 1ULL;
        policy_u64 pressure = ((policy_u64)c->load * SCHEDULER_POLICY_SCALE) / capacity;

        if (!has_r3 || pressure < min_pressure)
        {
          min_pressure = pressure;
          best_r3 = (policy_s32)cpu;
          has_r3 = 1;
        }
        else if(pressure == min_pressure)
        {
          if ((policy_s32)cpu == placement->prev_cpu)
          {
            best_r3 = (policy_s32)cpu;
          }
          
        }

        if ((policy_s32)cpu == placement->prev_cpu)
        {
          prev_pressure = pressure;
          prev_is_busy = 1;
        }
      }
  }

  /* Final evaluation of rules in strict order of priority */

  if (has_r1)
  {
    return best_r1;
  }

  if (has_r2)
  {
    return best_r2;
  }
  
  if (has_r3)
  {
    if (prev_is_busy && prev_pressure <= min_pressure + 128ULL)
    {
      return placement->prev_cpu;
    }
    
    return best_r3;
  }
  
  return SCHEDULER_POLICY_NO_CPU;
}
#endif