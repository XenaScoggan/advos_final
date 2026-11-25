/* Host stand-in for <scx/common.bpf.h>: just enough of BPF / sched_ext for scx_dyn2.bpf.c to compile
 * and run in a test process. Every kfunc is a call into the fake kernel of bpf_seam.c. */
#ifndef SEAM_SCX_COMMON_BPF_H
#define SEAM_SCX_COMMON_BPF_H
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "bpf_seam.h"

typedef uint8_t u8;   typedef uint16_t u16;   typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8;    typedef int16_t s16;    typedef int32_t s32;  typedef int64_t s64;
#include <linux/types.h> /* __u32 / __u64, as vmlinux.h provides them to the BPF build */

#define SEC(name)
#define __always_inline inline
#define __noinline __attribute__((noinline))
/* libbpf's own definitions (bpf_helpers.h): the map "shape" is encoded in pointer types */
#define __uint(name, val) int (*name)[val]
#define __type(name, val) __typeof__(val) *name
enum { BPF_MAP_TYPE_ARRAY = 2, BPF_MAP_TYPE_PERCPU_ARRAY = 6, BPF_MAP_TYPE_TASK_STORAGE = 29 };
#define BPF_F_NO_PREALLOC 1
#define BPF_LOCAL_STORAGE_GET_F_CREATE 1
#define bpf_for(i, start, end) for ((i) = (start); (i) < (end); (i)++)

#define SCX_DSQ_LOCAL SEAM_DSQ_LOCAL
#define SCX_DSQ_LOCAL_ON SEAM_DSQ_LOCAL_ON
#define SCX_ENQ_WAKEUP SEAM_ENQ_WAKEUP
#define SCX_KICK_IDLE (1ULL << 0)
#define SCX_KICK_PREEMPT (1ULL << 1)
#define CLOCK_MONOTONIC 1

/* bpf_timer: the fake keeps the callback so a test can fire one period (bseam_fire_timer) */
struct bpf_timer { uint64_t opaque[2]; };

struct scx_exit_info { int kind; };
struct scx_init_task_args { int fork; };
struct sched_ext_ops {
  void *select_cpu, *enqueue, *dispatch, *running, *stopping, *runnable, *quiescent, *init_task, *init, *exit;
  const char *name;
  u64 hotplug_seq;
};

#define BPF_STRUCT_OPS(name, ...) name(__VA_ARGS__)
#define BPF_STRUCT_OPS_SLEEPABLE(name, ...) name(__VA_ARGS__)
#define SCX_OPS_DEFINE(name, ...) struct sched_ext_ops name = {__VA_ARGS__}
#define UEI_DEFINE(name) int name
#define UEI_RECORD(uei, ei) ((void)(uei), (void)(ei))

/* fake kernel (bpf_seam.c) */
void *bpf_map_lookup_elem(void *map, const void *key);
void *bpf_task_storage_get(void *map, struct task_struct *p, void *value, u64 flags);
long bpf_strncmp(const char *s1, u32 n, const char *s2);
u64 bpf_ktime_get_ns(void);
u32 scx_bpf_nr_cpu_ids(void);
const struct cpumask *scx_bpf_get_online_cpumask(void);
const struct cpumask *scx_bpf_get_idle_cpumask(void);
void scx_bpf_put_cpumask(const struct cpumask *mask);
bool bpf_cpumask_test_cpu(u32 cpu, const struct cpumask *mask);
u32 bpf_cpumask_weight(const struct cpumask *mask);
bool scx_bpf_test_and_clear_cpu_idle(s32 cpu);
s32 scx_bpf_task_cpu(const struct task_struct *p);
s32 scx_bpf_select_cpu_dfl(struct task_struct *p, s32 prev_cpu, u64 wake_flags, bool *is_idle);
void scx_bpf_dsq_insert(struct task_struct *p, u64 dsq_id, u64 slice, u64 enq_flags);
s32 scx_bpf_dsq_nr_queued(u64 dsq_id);
bool scx_bpf_dsq_move_to_local(u64 dsq_id, u64 flags);
s32 scx_bpf_create_dsq(u64 dsq_id, s32 node);
void scx_bpf_kick_cpu(s32 cpu, u64 flags);
long bpf_timer_init(struct bpf_timer *timer, void *map, u64 flags);
long bpf_timer_set_callback(struct bpf_timer *timer, int (*cb)(void *map, int *key, struct bpf_timer *timer));
long bpf_timer_start(struct bpf_timer *timer, u64 nsecs, u64 flags);

#endif