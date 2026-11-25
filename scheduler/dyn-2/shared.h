/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Maps and types every part of dyn-2 uses. Same as dyn-1's shared.h, plus:
 *   - task_ctx timestamps for the controller's signal (controller.h);
 *   - cpu_running, the class each CPU is running now (borrowing.h);
 *   - slo_guard, the memtier p99 the loader forwards (the controller's safety net);
 *   - ctrl_report, what the controller decided last period (read by the loader's report line).
 * slo_limit is now written by the kernel (controller.h) and only read by the loader.
 */
#ifndef DYN2_SHARED_H
#define DYN2_SHARED_H

#include <scx/common.bpf.h>

#include "dyn2_abi.h"

/* Mutable file-scope globals. On BPF they must not be static: clang splits a static
 * struct global into per-field pieces (ctrl_cfg.0, ...) but still writes the whole
 * struct type into the .bss BTF, and the kernel rejects that BTF ("Invalid size").
 * Non-static globals are kept whole. The host seam keeps them static. */
#ifndef DYN2_GLOBAL
#if defined(__bpf__)
#define DYN2_GLOBAL
#else
#define DYN2_GLOBAL static
#endif
#endif

/* Host tests define this empty so they can change a value the kernel treats as constant. */
#ifndef DYN2_RODATA
#define DYN2_RODATA const
#endif

#define MAX_CPUS 64
#define DYN_SLICE_NS 1000000ULL

enum {
  CLASS_OTHER = 0,
  CLASS_SLO = 1,
  CLASS_SIDE = 2,
  CLASS_NR = 3,
};

/* cpu_running values besides a class: nothing scheduled, or a borrower already asked to leave. */
enum {
  RUN_IDLE = CLASS_NR,
  RUN_LEAVING = CLASS_NR + 1,
};

enum {
  DSQ_OTHER = 0,
  DSQ_SLO = 1,
  DSQ_SIDE = 2,
};

enum {
  STAT_OTHER = 0,
  STAT_SLO = 1,
  STAT_SIDE = 2,
  STAT_LOCAL = 3,
  /* Times a side core switched to background jobs. One per batch when
   * batching is on, one per job when it is off. */
  STAT_BATCH_SWITCH = 4,
  /* Background jobs run on a side core, batched or one at a time. */
  STAT_BATCH_JOB = 5,
  /* A side task started running on a memcached core (a borrow). */
  STAT_BORROW = 6,
  /* A borrower was preempted so a waiting memcached task gets its core back. */
  STAT_PREEMPT = 7,
  STAT_NR = 8,
};

struct task_ctx {
  u32 class;
  bool counted;
  u64 enq_ts;    /* memcached task: when it became runnable and started waiting, 0 = not waiting */
  u64 run_start; /* memcached task: when it started running, 0 = not running */
};

struct {
  __uint(type, BPF_MAP_TYPE_TASK_STORAGE);
  __uint(map_flags, BPF_F_NO_PREALLOC);
  __type(key, int);
  __type(value, struct task_ctx);
} task_ctx_stor SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, CLASS_NR);
} runnable SEC(".maps");

/* Owner of each CPU: CLASS_SLO (memcached's) or CLASS_SIDE. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, MAX_CPUS);
} cpu_class SEC(".maps");

/* What each CPU runs right now: a class, RUN_IDLE or RUN_LEAVING. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, MAX_CPUS);
} cpu_running SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __type(key, u32);
  __type(value, u64);
  __uint(max_entries, STAT_NR);
} stats SEC(".maps");

/* Online-CPU count for memcached. The controller (controller.h) writes it every period; the
 * loader only reads it, for the report line and the side-cores file. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, 1);
} slo_limit SEC(".maps");

/* Latest memtier sample, forwarded by the loader from the -f file (dyn2_abi.h). */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, struct slo_guard_val);
  __uint(max_entries, 1);
} slo_guard SEC(".maps");

/* The controller's last period, for the loader's report line (dyn2_abi.h). */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, struct ctrl_report_val);
  __uint(max_entries, 1);
} ctrl_report SEC(".maps");

/* Last time a side core stopped to run its pinned kernel threads. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u64);
  __uint(max_entries, MAX_CPUS);
} kthread_last SEC(".maps");

static __always_inline void stat_inc(u32 idx) {
  u64 *value = bpf_map_lookup_elem(&stats, &idx);

  if (value)
    *value += 1;
}

static __always_inline bool cpu_is_class(s32 cpu, u32 class) {
  u32 key, *slot;

  if (cpu < 0 || cpu >= MAX_CPUS)
    return false;
  key = (u32)cpu;
  slot = bpf_map_lookup_elem(&cpu_class, &key);
  return slot && *slot == class;
}

static __always_inline u32 cpu_running_get(s32 cpu) {
  u32 key, *slot;

  if (cpu < 0 || cpu >= MAX_CPUS)
    return RUN_IDLE;
  key = (u32)cpu;
  slot = bpf_map_lookup_elem(&cpu_running, &key);
  return slot ? *slot : RUN_IDLE;
}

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