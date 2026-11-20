#ifndef DYN1_SHARED_H
#define DYN1_SHARED_H

#include <scx/common.bpf.h>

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
  STAT_NR = 4,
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

/* Absolute online-CPU count for memcached. Zero means every online CPU. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, 1);
} slo_limit SEC(".maps");

/* minimum number of cores for memcached at all times.
 * Userspace writes it once, before attach. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, 1);
} slo_floor SEC(".maps");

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
