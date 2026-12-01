/* SPDX-License-Identifier: GPL-2.0 */
/**
 * @file shared.h
 * @brief Maps, types and small helpers every part of dyn-2 uses.
 *
 * Same as dyn-1's shared.h, plus:
 * - ::task_ctx timestamps for the controller's signal (controller.h);
 * - @c cpu_running, the class each CPU is running now (borrowing.h);
 * - @c slo_guard, the memtier p99 the loader forwards (the controller's safety net);
 * - @c ctrl_report, what the controller decided last period (read by the loader's report line).
 *
 * @c slo_limit is now written by the kernel (controller.h) and only read by the loader.
 */
#ifndef DYN2_SHARED_H
#define DYN2_SHARED_H

#include <scx/common.bpf.h>

#include "dyn2_abi.h"

#ifndef DYN2_GLOBAL
#if defined(__bpf__)
/**
 * @brief Storage class for mutable file-scope globals.
 *
 * On BPF they must not be static: clang splits a static struct global into per-field pieces
 * (@c ctrl_cfg.0, ...) but still writes the whole struct type into the @c .bss BTF, and the
 * kernel rejects that BTF ("Invalid size"). Non-static globals are kept whole. The host seam
 * keeps them static.
 */
#define DYN2_GLOBAL
#else
#define DYN2_GLOBAL static
#endif
#endif

/* Host tests define this empty so they can change a value the kernel treats as constant. */
#ifndef DYN2_RODATA
/**
 * @brief Qualifier for tunables the loader sets before attach (BPF rodata).
 *
 * @c const in the BPF build. Host tests define it empty so they can change a value the kernel
 * treats as constant.
 */
#define DYN2_RODATA const
#endif

/** @brief Highest number of CPUs the scheduler handles; sizes every per-CPU array map. */
#define MAX_CPUS 64
/** @brief Default time slice given to tasks: 1 ms. */
#define DYN_SLICE_NS 1000000ULL

/** @brief Task classes. */
enum {
  CLASS_OTHER = 0, /**< Any task that is neither memcached nor side load. */
  CLASS_SLO = 1,   /**< memcached: the latency-critical workload with an SLO. */
  CLASS_SIDE = 2,  /**< Side load (GAPBS, stress-ng): best effort. */
  CLASS_NR = 3,    /**< Number of classes. */
};

/** @brief Values of @c cpu_running other than a class. */
enum {
  RUN_IDLE = CLASS_NR, /**< Nothing scheduled on the CPU. */
  RUN_LEAVING = CLASS_NR + 1, /**< A borrower that has already been asked to leave. */
};

/** @brief Dispatch queue IDs, one per class. */
enum {
  DSQ_OTHER = 0, /**< Queue for ::CLASS_OTHER tasks. */
  DSQ_SLO = 1,   /**< Queue for ::CLASS_SLO (memcached) tasks. */
  DSQ_SIDE = 2,  /**< Queue for ::CLASS_SIDE tasks. */
};

/** @brief Indices into the per-CPU @c stats map. */
enum {
  STAT_OTHER = 0, /**< Tasks queued as ::CLASS_OTHER (incl. pinned kernel threads held for batching). */
  STAT_SLO = 1,   /**< ::CLASS_SLO tasks queued on ::DSQ_SLO. */
  STAT_SIDE = 2,  /**< ::CLASS_SIDE tasks queued on ::DSQ_SIDE. */
  STAT_LOCAL = 3, /**< Tasks dispatched straight to a CPU's local queue. */
  /** Times a side core switched to background jobs. One per batch when batching is on, one per
   *  job when it is off. */
  STAT_BATCH_SWITCH = 4,
  STAT_BATCH_JOB = 5, /**< Background jobs run on a side core, batched or one at a time. */
  STAT_BORROW = 6,    /**< A side task started running on a memcached core (a borrow). */
  STAT_PREEMPT = 7,   /**< A borrower was preempted so a waiting memcached task gets its core back. */
  STAT_NR = 8,        /**< Number of counters. */
};

/**
 * @brief Per-task state, kept in the @c task_ctx_stor task storage map.
 */
struct task_ctx {
  u32 class;     /**< The task's class (::CLASS_OTHER, ::CLASS_SLO or ::CLASS_SIDE). */
  bool counted;  /**< Whether the task is currently counted in the @c runnable map. */
  u64 enq_ts;    /**< memcached task: when it became runnable and started waiting; 0 = not waiting. */
  u64 run_start; /**< memcached task: when it started running; 0 = not running. */
};

/** @brief Task storage map holding a ::task_ctx for each task. */
struct {
  __uint(type, BPF_MAP_TYPE_TASK_STORAGE);
  __uint(map_flags, BPF_F_NO_PREALLOC);
  __type(key, int);
  __type(value, struct task_ctx);
} task_ctx_stor SEC(".maps");

/** @brief Number of runnable tasks in each class, indexed by class. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, CLASS_NR);
} runnable SEC(".maps");

/** @brief Owner of each CPU: ::CLASS_SLO (memcached's) or ::CLASS_SIDE. Indexed by CPU. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, MAX_CPUS);
} cpu_class SEC(".maps");

/** @brief What each CPU runs right now: a class, ::RUN_IDLE or ::RUN_LEAVING. Indexed by CPU. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, MAX_CPUS);
} cpu_running SEC(".maps");

/** @brief Per-CPU event counters, indexed by the @c STAT_* values; the loader sums the CPUs. */
struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __type(key, u32);
  __type(value, u64);
  __uint(max_entries, STAT_NR);
} stats SEC(".maps");

/**
 * @brief Number of cores memcached owns (single entry).
 *
 * The controller (controller.h) writes it every period. The loader only reads it, for the
 * report line and the side-cores file.
 */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, 1);
} slo_limit SEC(".maps");

/** @brief Latest memtier sample, forwarded by the loader from the @c -f file (single entry,
 *  see ::slo_guard_val). */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, struct slo_guard_val);
  __uint(max_entries, 1);
} slo_guard SEC(".maps");

/** @brief The controller's last period, for the loader's report line (single entry,
 *  see ::ctrl_report_val). */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, struct ctrl_report_val);
  __uint(max_entries, 1);
} ctrl_report SEC(".maps");

/** @brief Last time (ns) each side core stopped to run its pinned kernel threads. Indexed by CPU. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u64);
  __uint(max_entries, MAX_CPUS);
} kthread_last SEC(".maps");

/**
 * @brief Increment one counter of the @c stats map on the current CPU.
 *
 * @param[in] idx Counter to increment, one of the @c STAT_* values.
 */
static __always_inline void stat_inc(u32 idx) {
  u64 *value = bpf_map_lookup_elem(&stats, &idx);

  if (value)
    *value += 1;
}

/**
 * @brief Whether @p cpu is owned by @p class in @c cpu_class.
 *
 * @param[in] cpu   CPU to check.
 * @param[in] class Class to compare against.
 * @return true if the CPU is owned by @p class; false otherwise, including for a CPU outside
 *         [0, ::MAX_CPUS).
 */
static __always_inline bool cpu_is_class(s32 cpu, u32 class) {
  u32 key, *slot;

  if (cpu < 0 || cpu >= MAX_CPUS)
    return false;
  key = (u32)cpu;
  slot = bpf_map_lookup_elem(&cpu_class, &key);
  return slot && *slot == class;
}

/**
 * @brief What @p cpu is running right now, from @c cpu_running.
 *
 * @param[in] cpu CPU to look up.
 * @return A class, ::RUN_IDLE or ::RUN_LEAVING. ::RUN_IDLE for a CPU outside [0, ::MAX_CPUS).
 */
static __always_inline u32 cpu_running_get(s32 cpu) {
  u32 key, *slot;

  if (cpu < 0 || cpu >= MAX_CPUS)
    return RUN_IDLE;
  key = (u32)cpu;
  slot = bpf_map_lookup_elem(&cpu_running, &key);
  return slot ? *slot : RUN_IDLE;
}

/**
 * @brief Record what @p cpu is running right now in @c cpu_running.
 *
 * Does nothing for a CPU outside [0, ::MAX_CPUS).
 *
 * @param[in] cpu  CPU to update.
 * @param[in] what A class, ::RUN_IDLE or ::RUN_LEAVING.
 */
static __always_inline void cpu_running_set(s32 cpu, u32 what) {
  u32 key, *slot;

  if (cpu < 0 || cpu >= MAX_CPUS)
    return;
  key = (u32)cpu;
  slot = bpf_map_lookup_elem(&cpu_running, &key);
  if (slot)
    *slot = what;
}

#endif