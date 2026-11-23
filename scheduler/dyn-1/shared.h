#ifndef DYN1_SHARED_H
#define DYN1_SHARED_H

#include <scx/common.bpf.h>

/* Host tests define this empty so they can change a value the kernel treats as constant. */
#ifndef DYN1_RODATA
#define DYN1_RODATA const
#endif

#define MAX_CPUS 64
#define DYN_SLICE_NS 1000000ULL

enum {
  CLASS_OTHER = 0,
  CLASS_SLO = 1,
  CLASS_SIDE = 2,
  CLASS_NR = 3,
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
  STAT_NR = 6,
};

struct task_ctx {
  u32 class;
  bool counted;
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

struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, MAX_CPUS);
} cpu_class SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __type(key, u32);
  __type(value, u64);
  __uint(max_entries, STAT_NR);
} stats SEC(".maps");

/* Absolute online-CPU count for memcached. Userspace updates it while the
 * scheduler runs. Zero gives memcached no cores. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, 1);
} slo_limit SEC(".maps");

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

#endif
