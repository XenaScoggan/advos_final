/* SPDX-License-Identifier: GPL-2.0 */
/*
 * dyn-2, step 1: still dyn-1's policy, unchanged, so the runner and the tests can be
 * checked against a known baseline. Step 3 replaces the userspace threshold controller
 * with include/dyn2_controller.h driven by a bpf_timer; step 4 adds borrowing.
 *
 * Two-class scheduler. Memcached and the GAPBS side load never share a core
 * while the other class has a task that can run there. Cores move as a whole:
 * the first N online CPUs are memcached's. Userspace starts N at a quarter of
 * the test set. p99 under 60% of the SLO sheds one core, down to that quarter.
 * p99 at or above half the SLO jumps N to at least half and holds it there.
 * p99 at or above 80%, or a fast rise, adds cores up to the whole set.
 * Offline SMT siblings are skipped. This program refuses a limit below the
 * quarter floor.
 *
 * Tasks are identified by comm, re-read on every runnable/running/stopping
 * transition so an exec from sudo/taskset/stdbuf, or a pthread rename from
 * memcached to mc-worker, is noticed. There is no cgroup or pid list.
 */
#include <scx/common.bpf.h>

char _license[] SEC("license") = "GPL";

#define MAX_CPUS 64
#define DYN_SLICE_NS 1000000ULL
/* GAPBS keeps a side core for this long, then that core runs the kworkers
 * and ksoftirqd tasks that queued in the meantime. */
#define KTHREAD_BATCH_NS 200000000ULL
#define DSQ_KTHREAD_BASE 64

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

/* Last time a side core stopped to run its pinned kernel threads. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u64);
  __uint(max_entries, MAX_CPUS);
} kthread_last SEC(".maps");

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

/* Quarter of the -c test set. Userspace writes it once, before attach. */
struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __type(key, u32);
  __type(value, u32);
  __uint(max_entries, 1);
} slo_floor SEC(".maps");

UEI_DEFINE(uei);

static __always_inline void stat_inc(u32 idx) {
  u64* value = bpf_map_lookup_elem(&stats, &idx);

  if (value) *value += 1;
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
      comm_is(p, "sssp") || comm_is(p, "tc") || comm_is(p, "stress-ng") ||
      comm_is(p, "stress-ng-matri") || comm_is(p, "stress-ng-prime"))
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

/* An idle side core never calls dispatch, so a task on the shared side queue
 * would sit there. Wake the lowest idle side core; it pulls that queue. */
static __noinline void kick_idle_side(void) {
  const struct cpumask *idle;
  u32 cpu, nr = scx_bpf_nr_cpu_ids();

  if (nr > MAX_CPUS)
    nr = MAX_CPUS;
  idle = scx_bpf_get_idle_cpumask();
  bpf_for(cpu, 0, MAX_CPUS) {
    u32 key = cpu, *slot;

    if (cpu >= nr)
      break;
    if (!bpf_cpumask_test_cpu(cpu, idle))
      continue;
    slot = bpf_map_lookup_elem(&cpu_class, &key);
    if (!slot || *slot != CLASS_SIDE)
      continue;
    /* Claim it so the next queued task wakes a different idle core. */
    if (!scx_bpf_test_and_clear_cpu_idle(cpu))
      continue;
    // kick makes core run 1 dispatch cycle
    scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
    break;
  }
  scx_bpf_put_cpumask(idle);
}

static __always_inline bool cpu_is_class(s32 cpu, u32 class) {
  u32 key, *slot;

  if (cpu < 0 || cpu >= MAX_CPUS)
    return false;
  key = (u32)cpu;
  slot = bpf_map_lookup_elem(&cpu_class, &key);
  return slot && *slot == class;
}

static __always_inline u64 kthread_dsq(u32 cpu) {
  return DSQ_KTHREAD_BASE + cpu;
}

/* True when this side core has pinned kernel work older than one batch. */
static __always_inline bool side_kthreads_due(s32 cpu) {
  u32 key = (u32)cpu;
  u64 *last, now;

  if (scx_bpf_dsq_nr_queued(kthread_dsq(key)) <= 0)
    return false;
  last = bpf_map_lookup_elem(&kthread_last, &key);
  if (!last)
    return false;
  now = bpf_ktime_get_ns();
  if (*last && now - *last < KTHREAD_BATCH_NS)
    return false;
  *last = now;
  return true;
}

static __always_inline void gauge_add(u32 class, int delta) {
  u32 *value = bpf_map_lookup_elem(&runnable, &class);

  if (value) // if not NULL (not failed to lookup)
    __sync_fetch_and_add(value, delta);
}

// labels one CPU as either memcached's (CLASS_SLO) or sideload's (CLASS_SIDE)
static __noinline void assign_cpu(u32 cpu, const struct cpumask *online,
                                  u32 want, u32 *given) {
  // given = how many online CPUs have already been given to memcached during
  // this pass
  u32 key = cpu, next, *slot;
  // false if it's the offlined thread (SMT disabled)
  bool on = bpf_cpumask_test_cpu(cpu, online);

  slot = bpf_map_lookup_elem(&cpu_class, &key);
  if (!slot) // failed to lookup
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
  u32 online_nr = 0, want, given = 0, cpu, zero = 0, *limit, *floor;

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
  floor = bpf_map_lookup_elem(&slo_floor, &zero);
  if (floor && want < *floor)
    want = *floor;
  if (want > online_nr)
    want = online_nr;

  bpf_for(cpu, 0, MAX_CPUS) {
    if (cpu >= nr)
      break;
    assign_cpu(cpu, online, want, &given);
  }

  // releases the online-CPU mask ptr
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

// chooses a CPU that already belongs to this task's class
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

    // p->cpus_ptr is task's allowed set, so a CPU outside that set is skipped
    if (!bpf_cpumask_test_cpu(cpu, p->cpus_ptr))
      continue;

    slot = bpf_map_lookup_elem(&cpu_class, &key);
    // skip a CPU not labeled with this task's class, or failed to lookup
    if (!slot || *slot != class)
      continue;

    if (match < 0 || (s32)cpu == prev_cpu)
      match = cpu;

    // same choice, but only for idle CPUs
    if (bpf_cpumask_test_cpu(cpu, idle) &&
        (idle_match < 0 || (s32)cpu == prev_cpu))
      idle_match = cpu;
  }
  scx_bpf_put_cpumask(idle);

  // 1. return idle CPU of the right class
  // claims the idle CPU so two wakeups cannot both take it
  if (idle_match >= 0 && scx_bpf_test_and_clear_cpu_idle(idle_match)) {
    *is_idle = true;
    return idle_match;
  }

  // the claim fails, or there was no idle CPU of this class
  // 2. return busy CPU of the right class
  *is_idle = false;
  if (match >= 0)
    return match;

  // 3. return previous CPU if it's still allowed
  if (prev_cpu >= 0 && bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr))
    return prev_cpu;

  // prev_cpu can be different from scx_bpf_task_cpu(p) when the task is asleep
  // and the kernel wants the next wake to land somewhere else. An affinity
  // change, a CPU going offline, etc.

  // 4. return the task's current CPU where the task fell asleep
  return scx_bpf_task_cpu(p);
}

// Runs only on the wake path, after dyn_runnable, to pick a CPU.
// If that CPU is idle, the task is inserted straight onto that CPU's local
// queue and dyn_enqueue is skipped.
s32 BPF_STRUCT_OPS(dyn_select_cpu, struct task_struct* p, s32 prev_cpu, u64 wake_flags)
{
  struct task_ctx* task = task_ctx(p);
  u32 class = task ? task->class : classify(p);
  bool is_idle = false;
  s32 cpu;

  if (class == CLASS_OTHER)
  {
    // built-in picker
    cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
  }
  else
  {
    // Memcached and GAPBS here
    cpu = pick_class_cpu(p, prev_cpu, class, &is_idle);
  }

  if (is_idle) 
  { // chosen cpu is idle, insert task into local queue
    stat_inc(STAT_LOCAL);
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, DYN_SLICE_NS, 0);
    // skips dyn_enqueue
  }
  return cpu;
}

// dyn_enqueue puts task on local/shared queue for its class,
// dyn_dispatch pulls it onto a core of that class later.

// Runs when the task still needs a queue: the wake target was busy, or a task
// that was already running gave up the CPU but is still runnable (slice
// expired, preempted, or yielded).
void BPF_STRUCT_OPS(dyn_enqueue, struct task_struct *p, u64 enq_flags) {
  struct task_ctx *task = task_ctx(p);
  u32 class = task ? task->class : classify(p);
  s32 cpu = scx_bpf_task_cpu(p);

  /* A pinned task on a GAPBS core waits in that core's batch and runs with
   * the others every KTHREAD_BATCH_NS. On a memcached core it stays on the
   * local queue so it runs on the next slice. */
  if (p->nr_cpus_allowed == 1 && cpu >= 0 && cpu < MAX_CPUS) {
    if (cpu_is_class(cpu, CLASS_SIDE)) {
      stat_inc(STAT_OTHER);
      scx_bpf_dsq_insert(p, kthread_dsq((u32)cpu), DYN_SLICE_NS, enq_flags);
      return;
    }
    stat_inc(STAT_LOCAL);
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL_ON | (u32)cpu, DYN_SLICE_NS, enq_flags);
    return;
  }
  /* The thread that just ran on a GAPBS core keeps that core, unless its
   * batched kernel threads are due. Then it goes to the shared queue so
   * dispatch can run that batch first. */
  if (class == CLASS_SIDE && !(enq_flags & SCX_ENQ_WAKEUP) &&
      cpu_is_class(cpu, CLASS_SIDE) && !side_kthreads_due(cpu)) {
    stat_inc(STAT_LOCAL);
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, DYN_SLICE_NS, enq_flags);
    return;
  }

  stat_inc(class);
  scx_bpf_dsq_insert(p, dsq_of(class), DYN_SLICE_NS, enq_flags);
  if (class == CLASS_SIDE)
    kick_idle_side();
}

// Runs when a CPU has finished its current task and its local queue is empty,
// so it needs the next one. It pulls from that core's own class queue, then
// from the other-class queue.
void BPF_STRUCT_OPS(dyn_dispatch, s32 cpu, struct task_struct *prev) {
  u32 key = cpu, *slot, class;
  u64 own;

  (void)prev;
  if (cpu < 0 || cpu >= MAX_CPUS)
    return;

  slot = bpf_map_lookup_elem(&cpu_class, &key);
  class = slot ? *slot : CLASS_SIDE;
  if (class == CLASS_SLO)
    own = DSQ_SLO;
  else if (class == CLASS_SIDE)
    own = DSQ_SIDE;
  else
    own = DSQ_OTHER;

  // memcached core never runs PageRank; PageRank core never runs memcached.
  // The other class keeps the cores that are not in this set.

  // A side core first runs the pinned kernel threads that came due.
  if (class == CLASS_SIDE) {
    u32 n;

    bpf_for(n, 0, 8) {
      if (!scx_bpf_dsq_move_to_local(kthread_dsq((u32)cpu), 0))
        break;
    }
  }

  // returns true when it moved a task onto this CPU
  // false when queue empty
  if (scx_bpf_dsq_move_to_local(own, 0))
    return;

  // A memcached or PageRank core then takes a task from DSQ_OTHER
  if (own != DSQ_OTHER)
    scx_bpf_dsq_move_to_local(DSQ_OTHER, 0);
}

// runs just as the task begins executing on the CPU.
void BPF_STRUCT_OPS(dyn_running, struct task_struct *p) {
  struct task_ctx *task = task_ctx(p);

  if (task)
    recount(p, task);
}

// runs when it leaves the CPU.
// `runnable` == true if it will be queued again (preempted or out of slice)
// `runnable` == false if it is about to sleep.
void BPF_STRUCT_OPS(dyn_stopping, struct task_struct *p, bool runnable) {
  struct task_ctx *task = task_ctx(p);

  (void)runnable;
  if (task)
    recount(p, task);
}

// Runs when a task becomes runnable, on a wake or a fresh fork,
// before it is placed on a queue.
// NOT called when running task is preempted (task never stops being runnable).
// Runnable count goes up and cores may be reassigned.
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

// Runs when a task stops being runnable: it blocks or exits.
// Runnable count goes down and cores may be reassigned.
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

// runs when a task first comes under this scheduler:
// 1. every task that already exists at attach time
// 2. each new task as it is forked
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
  return 0;
}

// runs when sched is attached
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
    ret = scx_bpf_create_dsq(DSQ_KTHREAD_BASE + cpu, -1);
    if (ret)
      return ret;
  }
  assign_cores();
  return 0;
}

// runs when sched is detached
void BPF_STRUCT_OPS(dyn_exit, struct scx_exit_info *ei) { UEI_RECORD(uei, ei); }

SCX_OPS_DEFINE(dyn_ops, .select_cpu = (void *)dyn_select_cpu,
               .enqueue = (void *)dyn_enqueue, .dispatch = (void *)dyn_dispatch,
               .running = (void *)dyn_running, .stopping = (void *)dyn_stopping,
               .runnable = (void *)dyn_runnable,
               .quiescent = (void *)dyn_quiescent,
               .init_task = (void *)dyn_init_task, .init = (void *)dyn_init,
               .exit = (void *)dyn_exit, .name = "dyn2");