/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Two-class scheduler. Memcached and the GAPBS side load never share a core
 * while the other class has a task that can run there. Cores move as a whole:
 * the first N online CPUs are memcached's. N starts as every core and drops
 * by one only when the client p99 is comfortably under the SLO. Offline SMT
 * siblings are skipped. At least two online CPUs stay with memcached.
 *
 * Tasks are identified by comm, re-read on every runnable/running/stopping
 * transition so an exec from sudo/taskset/stdbuf, or a pthread rename from
 * memcached to mc-worker, is noticed. There is no cgroup or pid list.
 */
#include <scx/common.bpf.h>

char _license[] SEC("license") = "GPL";

#define MAX_CPUS 64
#define DYN_SLICE_NS 1000000ULL
/* Two real cores, so a quiet gap does not hand every test core to PageRank. */
#define SLO_FLOOR 2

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

/* One user queue per CPU. The running thread is not on it; only waiters are. */
#define SIDE_CPU_DSQ(cpu) (64ULL + (u64)(cpu))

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
  /* Last CPU this task ran on. -1 until the first time it runs. */
  s32 cpu;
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

UEI_DEFINE(uei);

static __always_inline void stat_inc(u32 idx) {
  u64 *value = bpf_map_lookup_elem(&stats, &idx);

  if (value)
    *value += 1;
}

static __always_inline struct task_ctx *task_ctx(struct task_struct *p) {
  return bpf_task_storage_get(&task_ctx_stor, p, 0, 0);
}

static __always_inline bool comm_is(struct task_struct *p, const char *name) {
  return bpf_strncmp(p->comm, sizeof(p->comm), name) == 0;
}

/* The main thread keeps comm "memcached". Workers and helpers rename
 * themselves to mc-worker, mc-lrumaint, and the other mc-* names. */
static __always_inline bool is_memcached(struct task_struct *p) {
  return comm_is(p, "memcached") ||
         (p->comm[0] == 'm' && p->comm[1] == 'c' && p->comm[2] == '-');
}

static __always_inline u32 classify(struct task_struct *p) {
  if (is_memcached(p))
    return CLASS_SLO;
  if (comm_is(p, "pr") || comm_is(p, "pr_spmv") || comm_is(p, "bc") ||
      comm_is(p, "bfs") || comm_is(p, "cc") || comm_is(p, "cc_sv") ||
      comm_is(p, "sssp") || comm_is(p, "tc"))
    return CLASS_SIDE;
  return CLASS_OTHER;
}

static __always_inline u64 dsq_of(u32 class) {
  if (class == CLASS_SLO)
    return DSQ_SLO;
  if (class == CLASS_SIDE)
    return DSQ_SIDE;
  return DSQ_OTHER;
}

static __always_inline void gauge_add(u32 class, int delta) {
  u32 *value = bpf_map_lookup_elem(&runnable, &class);

  if (value)
    __sync_fetch_and_add(value, delta);
}

// labels one CPU as either memcached's (CLASS_SLO) or sideload's (CLASS_SIDE)
static __noinline void assign_cpu(u32 cpu, const struct cpumask *online,
                                  u32 want, u32 *given) {
  // given = how many online CPUs have already been given to memcached during
  // this pass
  u32 key = cpu, next, *slot;
  bool on = bpf_cpumask_test_cpu(cpu, online);

  slot = bpf_map_lookup_elem(&cpu_class, &key);
  if (!slot)
    return;

  if (on && *given < want) {
    next = CLASS_SLO;
    (*given)++;
  } else {
    next = CLASS_SIDE;
  }
  if (*slot == next)
    return;

  // updates cpu_class map
  *slot = next;

  // force that CPU to reschedule now
  // W/o it, a task from class that just lost the core would keep running
  // until its 1 ms slice ran out or it blocked.
  // An idle CPU would stay idle until something woke it.
  // With kick, current task is preempted and put back on its own class's queue.
  if (on)
    scx_bpf_kick_cpu(cpu, SCX_KICK_PREEMPT);
}

/* The first `slo_limit` online CPUs are memcached's. SMT siblings are offline
 * and must not consume a slot. A limit of zero keeps every online CPU. */
static __noinline void assign_cores(void) {
  const struct cpumask *online;
  // [0, nr)
  u32 nr = scx_bpf_nr_cpu_ids();
  u32 online_nr = 0, want, given = 0, cpu, zero = 0, *limit;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  online = scx_bpf_get_online_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    // check if the cpu is online (in mask)
    if (bpf_cpumask_test_cpu(cpu, online))
      online_nr++;
  }

  // limit == 0 means every online CPU is memcached's
  limit = bpf_map_lookup_elem(&slo_limit, &zero);

  // how many online CPUs memcached should keep
  want = (!limit || *limit == 0) ? online_nr : *limit;
  if (want < SLO_FLOOR)
    want = SLO_FLOOR;
  if (want > online_nr)
    want = online_nr;
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    assign_cpu(cpu, online, want, &given);
  }
  scx_bpf_put_cpumask(online);
}

static __always_inline void recount(struct task_struct *p,
                                    struct task_ctx *task) {
  u32 next = classify(p);

  if (task->counted && next != task->class) {
    gauge_add(task->class, -1);
    gauge_add(next, 1);
    assign_cores();
  }
  task->class = next;
}

static __always_inline bool cpu_is_class(struct task_struct *p, s32 cpu,
                                         u32 class) {
  u32 key, *slot;

  if (cpu < 0 || cpu >= MAX_CPUS)
    return false;
  if (!bpf_cpumask_test_cpu(cpu, p->cpus_ptr))
    return false;
  key = (u32)cpu;
  slot = bpf_map_lookup_elem(&cpu_class, &key);
  return slot && *slot == class;
}

/* Prefer the previous CPU when it still belongs to the side load, otherwise
 * the lowest side CPU the task is allowed to run on. */
static __noinline s32 find_side_cpu(struct task_struct *p, s32 prev) {
  u32 cpu, nr = scx_bpf_nr_cpu_ids();
  s32 match = -1;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  if (cpu_is_class(p, prev, CLASS_SIDE))
    return prev;
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    if (!cpu_is_class(p, (s32)cpu, CLASS_SIDE))
      continue;
    match = (s32)cpu;
    break;
  }
  return match;
}

static __noinline s32 pick_class_cpu(struct task_struct *p, s32 prev_cpu,
                                     u32 class, bool *is_idle) {
  const struct cpumask *idle;
  u32 cpu, nr = scx_bpf_nr_cpu_ids();
  s32 match = -1, idle_match = -1;

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  idle = scx_bpf_get_idle_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    u32 key = cpu, *slot;

    if (cpu >= nr)
      break;
    if (!bpf_cpumask_test_cpu(cpu, p->cpus_ptr))
      continue;
    slot = bpf_map_lookup_elem(&cpu_class, &key);
    if (!slot || *slot != class)
      continue;
    if (match < 0 || (s32)cpu == prev_cpu)
      match = cpu;
    if (bpf_cpumask_test_cpu(cpu, idle) &&
        (idle_match < 0 || (s32)cpu == prev_cpu))
      idle_match = cpu;
  }
  scx_bpf_put_cpumask(idle);

  if (idle_match >= 0 && scx_bpf_test_and_clear_cpu_idle(idle_match)) {
    *is_idle = true;
    return idle_match;
  }
  *is_idle = false;
  if (match >= 0)
    return match;
  if (prev_cpu >= 0 && bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr))
    return prev_cpu;
  return scx_bpf_task_cpu(p);
}

s32 BPF_STRUCT_OPS(dyn_select_cpu, struct task_struct *p, s32 prev_cpu,
                   u64 wake_flags) {
  struct task_ctx *task = task_ctx(p);
  u32 class = task ? task->class : classify(p);
  bool is_idle = false;
  s32 cpu;

  if (class == CLASS_SIDE && task &&
      cpu_is_class(p, task->cpu, CLASS_SIDE)) {
    const struct cpumask *idle = scx_bpf_get_idle_cpumask();
    bool home_idle = bpf_cpumask_test_cpu(task->cpu, idle);

    scx_bpf_put_cpumask(idle);
    /* Stay on the core that already has this thread's cache. */
    cpu = task->cpu;
    if (home_idle && scx_bpf_test_and_clear_cpu_idle(cpu))
      is_idle = true;
  } else if (class == CLASS_OTHER) {
    cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
  } else {
    cpu = pick_class_cpu(p, prev_cpu, class, &is_idle);
  }
  if (is_idle) {
    stat_inc(STAT_LOCAL);
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, DYN_SLICE_NS, 0);
  }
  return cpu;
}

void BPF_STRUCT_OPS(dyn_enqueue, struct task_struct *p, u64 enq_flags) {
  struct task_ctx *task = task_ctx(p);
  u32 class = task ? task->class : classify(p);
  s32 home;

  stat_inc(class);
  if (class != CLASS_SIDE) {
    scx_bpf_dsq_insert(p, dsq_of(class), DYN_SLICE_NS, enq_flags);
    return;
  }
  /* Waiters sit on their own core's queue. The running thread is not in it,
   * so an idle core can take a waiter without moving the thread that is on
   * the CPU. */
  home = task ? task->cpu : -1;
  if (!cpu_is_class(p, home, CLASS_SIDE))
    home = find_side_cpu(p, scx_bpf_task_cpu(p));
  if (home < 0) {
    scx_bpf_dsq_insert(p, DSQ_SIDE, DYN_SLICE_NS, enq_flags);
    return;
  }
  scx_bpf_dsq_insert(p, SIDE_CPU_DSQ(home), DYN_SLICE_NS, enq_flags);
  scx_bpf_kick_cpu(home, SCX_KICK_IDLE);
}

/* One call per CPU so the verifier does not replay the body for every id.
 * Take a waiter only while that core is still running a side thread. A queue
 * whose only task is the thread that just finished its slice belongs to an
 * idle core, and that thread stays there. */
static __noinline bool steal_waiter(s32 from) {
  const struct cpumask *idle;
  s32 queued;
  u32 key, *slot;
  bool busy;

  if (from < 0 || from >= MAX_CPUS)
    return false;
  key = (u32)from;
  slot = bpf_map_lookup_elem(&cpu_class, &key);
  if (!slot || *slot != CLASS_SIDE)
    return false;
  queued = scx_bpf_dsq_nr_queued(SIDE_CPU_DSQ(from));
  if (queued < 1)
    return false;
  idle = scx_bpf_get_idle_cpumask();
  busy = !bpf_cpumask_test_cpu((u32)from, idle);
  scx_bpf_put_cpumask(idle);
  if (!busy)
    return false;
  return scx_bpf_dsq_move_to_local(SIDE_CPU_DSQ(from), 0);
}

static __noinline bool steal_side(s32 self) {
  u32 cpu, nr = scx_bpf_nr_cpu_ids();

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    if ((s32)cpu == self)
      continue;
    if (steal_waiter((s32)cpu))
      return true;
  }
  return false;
}

/* A side thread with nobody waiting keeps the core. The tick would otherwise
 * zero the slice and put the thread back on its queue, where another core
 * can take it. */
void BPF_STRUCT_OPS(dyn_tick, struct task_struct *p) {
  struct task_ctx *task = task_ctx(p);
  s32 cpu, queued;

  if (!task || task->class != CLASS_SIDE || p->scx.slice)
    return;
  cpu = task->cpu;
  if (!cpu_is_class(p, cpu, CLASS_SIDE))
    return;
  queued = scx_bpf_dsq_nr_queued(SIDE_CPU_DSQ(cpu));
  if (queued > 0)
    return;
  p->scx.slice = DYN_SLICE_NS;
}

void BPF_STRUCT_OPS(dyn_dispatch, s32 cpu, struct task_struct *prev) {
  u32 key = cpu, *slot, class;

  (void)prev;
  if (cpu < 0 || cpu >= MAX_CPUS)
    return;
  slot = bpf_map_lookup_elem(&cpu_class, &key);
  class = slot ? *slot : CLASS_SIDE;
  if (class == CLASS_SLO && scx_bpf_dsq_move_to_local(DSQ_SLO, 0))
    return;
  if (class == CLASS_SIDE) {
    /* Own waiters first. If this core has none, take one waiter from a
     * busy side core. The thread running there stays there. */
    if (scx_bpf_dsq_move_to_local(SIDE_CPU_DSQ(cpu), 0))
      return;
    if (steal_side(cpu))
      return;
    if (scx_bpf_dsq_move_to_local(DSQ_SIDE, 0))
      return;
  }
  scx_bpf_dsq_move_to_local(DSQ_OTHER, 0);
}

void BPF_STRUCT_OPS(dyn_running, struct task_struct *p) {
  struct task_ctx *task = task_ctx(p);

  if (!task)
    return;
  recount(p, task);
  task->cpu = scx_bpf_task_cpu(p);
}

void BPF_STRUCT_OPS(dyn_stopping, struct task_struct *p, bool runnable) {
  struct task_ctx *task = task_ctx(p);

  (void)runnable;
  if (task)
    recount(p, task);
}

void BPF_STRUCT_OPS(dyn_runnable, struct task_struct *p, u64 enq_flags) {
  struct task_ctx *task = task_ctx(p);

  (void)enq_flags;
  if (!task)
    return;
  task->class = classify(p);
  if (!task->counted) {
    gauge_add(task->class, 1);
    task->counted = true;
    assign_cores();
  }
}

void BPF_STRUCT_OPS(dyn_quiescent, struct task_struct *p, u64 deq_flags) {
  struct task_ctx *task = task_ctx(p);

  (void)deq_flags;
  if (!task)
    return;
  recount(p, task);
  if (task->counted) {
    gauge_add(task->class, -1);
    task->counted = false;
    assign_cores();
  }
}

s32 BPF_STRUCT_OPS(dyn_init_task, struct task_struct *p,
                   struct scx_init_task_args *args) {
  struct task_ctx *task;

  (void)args;
  task = bpf_task_storage_get(&task_ctx_stor, p, 0,
                              BPF_LOCAL_STORAGE_GET_F_CREATE);
  if (!task)
    return -ENOMEM;
  task->class = CLASS_OTHER;
  task->counted = false;
  task->cpu = -1;
  return 0;
}

s32 BPF_STRUCT_OPS_SLEEPABLE(dyn_init) {
  s32 ret;
  u32 cpu;

  if (scx_bpf_nr_cpu_ids() > MAX_CPUS)
    return -E2BIG;
  ret = scx_bpf_create_dsq(DSQ_SLO, -1);
  if (ret)
    return ret;
  ret = scx_bpf_create_dsq(DSQ_SIDE, -1);
  if (ret)
    return ret;
  ret = scx_bpf_create_dsq(DSQ_OTHER, -1);
  if (ret)
    return ret;
  bpf_for(cpu, 0, MAX_CPUS) {
    ret = scx_bpf_create_dsq(SIDE_CPU_DSQ(cpu), -1);
    if (ret)
      return ret;
  }
  assign_cores();
  return 0;
}

void BPF_STRUCT_OPS(dyn_exit, struct scx_exit_info *ei) { UEI_RECORD(uei, ei); }

SCX_OPS_DEFINE(dyn_ops, .select_cpu = (void *)dyn_select_cpu,
               .enqueue = (void *)dyn_enqueue, .dispatch = (void *)dyn_dispatch,
               .running = (void *)dyn_running, .stopping = (void *)dyn_stopping,
               .tick = (void *)dyn_tick,
               .runnable = (void *)dyn_runnable,
               .quiescent = (void *)dyn_quiescent,
               .init_task = (void *)dyn_init_task, .init = (void *)dyn_init,
               .exit = (void *)dyn_exit, .name = "dyn1");
