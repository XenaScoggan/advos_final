/* SPDX-License-Identifier: GPL-2.0 */
/* Shared virtual-time dispatch, adapted from the pinned kernel's scx_simple. */
struct scx_cid_topo;
#define __SCX_CID_BPF_H
#include <scx/common.bpf.h>
#define SCHEDULER_POLICY_BPF
#ifndef LAB3_POLICY_HEADER
#define LAB3_POLICY_HEADER "include/scheduler_policy.h"
#endif
#include LAB3_POLICY_HEADER
#include "stats.h"

char _license[] SEC("license") = "GPL";
#define SHARED_DSQ 0
#define LAB3_SLICE_NS 1000000ULL
static u64 vtime_now;
UEI_DEFINE(uei);

_Static_assert(sizeof(struct scheduler_policy_state) <=
		       SCHEDULER_POLICY_STATE_MAX_BYTES,
	       "policy state exceeds 128 bytes");
struct task_ctx {
	struct scheduler_policy_state policy;
	u64 started_at_ns;
	u64 pending_stop_ns;
	u64 pending_service_ns;
	u32 pending_weight;
	u32 capacity;
	bool pending_stop;
	bool sleeping;
};
struct {
	__uint(type, BPF_MAP_TYPE_TASK_STORAGE);
	__uint(map_flags, BPF_F_NO_PREALLOC);
	__type(key, int);
	__type(value, struct task_ctx);
} task_ctx_stor SEC(".maps");
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__type(key, u32);
	__type(value, u64);
	__uint(max_entries, LAB3_STAT_COUNT);
} stats SEC(".maps");
/* A placement snapshot exceeds the BPF stack limit. Each callback runs with
 * preemption disabled, so this scratch entry belongs to its current CPU. */
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__type(key, u32);
	__type(value, struct scheduler_policy_placement);
	__uint(max_entries, 1);
} placement_scratch SEC(".maps");
struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__type(key, u32);
	__type(value, u32);
	__uint(max_entries, SCHEDULER_POLICY_MAX_CPUS);
} cpu_load SEC(".maps");

struct cpu_current {
	u32 capacity;
	u32 weight;
	u32 busy;
	u64 position;
	u64 started_at_ns;
};
struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__type(key, u32);
	__type(value, struct cpu_current);
	__uint(max_entries, SCHEDULER_POLICY_MAX_CPUS);
} cpu_current SEC(".maps");

static __always_inline void stat_add(u32 index, u64 amount)
{
	u64 *value = bpf_map_lookup_elem(&stats, &index);
	if (value)
		*value += amount;
}
static __always_inline struct task_ctx *task_ctx(struct task_struct *p)
{
	return bpf_task_storage_get(&task_ctx_stor, p, 0, 0);
}

/* stopping(false) also precedes quiescent for a scheduling-property change.
 * Defer that service sample until quiescent supplies SCX_DEQ_SLEEP, so changing
 * affinity cannot manufacture a sleep or a burst discount. */
static __always_inline void finish_stopping(struct task_struct *p,
					    struct task_ctx *task, u64 now,
					    u64 service, u32 weight,
					    bool runnable)
{
	struct scheduler_policy_stopping_action action;
	u64 charge, minimum = (service + 3) / 4;

	action = scheduler_policy_stopping(&task->policy, now, service,
					   runnable);
	if (!action.accepted) {
		stat_add(LAB3_STAT_INVALID, 1);
		return;
	}
	charge = action.service_charge_ns;
	if (charge < minimum || charge > 4 * service) {
		stat_add(LAB3_STAT_INVALID, 1);
		charge = service;
	}
	student_queue_account(&task->policy.queue, service, charge, weight, runnable);
	scx_bpf_task_set_dsq_vtime(p, student_queue_position(&task->policy.queue));
	task->sleeping = !runnable;
	stat_add(LAB3_STAT_STOPPING, 1);
	stat_add(LAB3_STAT_SERVICE, service);
	stat_add(LAB3_STAT_CHARGE, charge);
}

static __always_inline void finish_pending(struct task_struct *p,
					   struct task_ctx *task, bool runnable)
{
	if (!task->pending_stop)
		return;
	finish_stopping(p, task, task->pending_stop_ns,
			task->pending_service_ns, task->pending_weight,
			runnable);
	task->pending_stop = false;
}

/*
SCHEDULER_POLICY_INLINE policy_u32 student_should_preempt(policy_u64 waking_pos, policy_u64 latest_pos)
{
	return 1;
}
*/
/*
static __always_inline void maybe_preempt(struct task_struct *p) 
{
	s32 victim = -1;
	u64 now = bpf_ktime_get_ns(); 
	u64 latest_pos = 0;
	u32 nr = scx_bpf_nr_cpu_ids(); 
	u32 cpu;

	SCHEDULER_POLICY_FOR_EACH_CPU(cpu) {
		struct cpu_current *ccurr;
		u64 pos, service;

		if (cpu >= nr) break;
		if (!bpf_cpumask_test_cpu(cpu, p->cpus_ptr)) continue;
		
		ccurr = bpf_map_lookup_elem(&cpu_current, &cpu);
		if (!ccurr || !ccurr->busy || !ccurr->weight || now < ccurr->started_at_ns) continue;

		service = scheduler_policy_service (now - ccurr->started_at_ns, ccurr->capacity);
		pos = ccurr->position + ((service * 100) / ccurr->weight) + ((service * 100) % ccurr->weight != 0);

		if (victim < 0 || scheduler_policy_vtime_before(latest_pos, pos)) {
			latest_pos = pos;
			victim = cpu;
		}
	}

	if (victim >= 0 && student_should_preempt(p->scx.dsq_vtime, latest_pos))
		scx_bpf_kick_cpu(victim, SCX_KICK_PREEMPT);

}
*/

s32 BPF_STRUCT_OPS(lab3_select_cpu, struct task_struct *p, s32 prev_cpu,
		   u64 wake_flags)
{
	const struct cpumask *idle, *online;
	struct scheduler_policy_placement *view;
	struct task_ctx *task = task_ctx(p);
	u32 zero = 0, nr = scx_bpf_nr_cpu_ids(), cpu;
	s32 selected;
	bool is_idle = false;

	stat_add(LAB3_STAT_SELECT, 1);
	view = bpf_map_lookup_elem(&placement_scratch, &zero);
	if (!view || !task || nr > SCHEDULER_POLICY_MAX_CPUS)
		goto fallback;
	/* A migration may omit quiescent/runnable; finish its old sample before
	 * placement observes load at the current timestamp. */
	finish_pending(p, task, true);
	view->now_ns = bpf_ktime_get_ns();
	view->allowed_mask = 0;
	view->nr_cpus = nr;
	view->prev_cpu = prev_cpu;
	idle = scx_bpf_get_idle_cpumask();
	online = scx_bpf_get_online_cpumask();
	SCHEDULER_POLICY_FOR_EACH_CPU(cpu)
	{
		u32 *load;
		if (cpu >= nr)
			break;
		if (bpf_cpumask_test_cpu(cpu, p->cpus_ptr) &&
		    bpf_cpumask_test_cpu(cpu, online))
			view->allowed_mask |= 1ULL << cpu;
		view->cpus[cpu].capacity = scx_bpf_cpuperf_cap(cpu);
		load = bpf_map_lookup_elem(&cpu_load, &cpu);
		view->cpus[cpu].load = load ? *load : 0;
		view->cpus[cpu].idle = bpf_cpumask_test_cpu(cpu, idle);
	}
	scx_bpf_put_cpumask(online);
	scx_bpf_put_idle_cpumask(idle);
	selected = scheduler_policy_select_cpu(&task->policy, view);
	if (selected < 0 || selected >= nr ||
	    selected >= SCHEDULER_POLICY_MAX_CPUS ||
	    !(view->allowed_mask & (1ULL << selected))) {
		stat_add(LAB3_STAT_INVALID, 1);
		goto fallback;
	}
	is_idle = scx_bpf_test_and_clear_cpu_idle(selected);
	goto enqueue;
fallback:
	selected = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
enqueue:
	if (is_idle) {
		stat_add(LAB3_STAT_LOCAL, 1);
		scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, LAB3_SLICE_NS, 0);
	}
	return selected;
}

void BPF_STRUCT_OPS(lab3_enqueue, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *task = task_ctx(p);
	if (task)
		finish_pending(p, task, true);
	stat_add(LAB3_STAT_GLOBAL, 1);
	scx_bpf_dsq_insert_vtime(p, SHARED_DSQ, LAB3_SLICE_NS, p->scx.dsq_vtime,
				 enq_flags);
	// if (task && (enq_flags & SCX_ENQ_WAKEUP)) // Preemption disabled for this sched!
	//	maybe_preempt(p);
}
void BPF_STRUCT_OPS(lab3_dispatch, s32 cpu, struct task_struct *prev)
{
	scx_bpf_dsq_move_to_local(SHARED_DSQ, 0);
}
void BPF_STRUCT_OPS(lab3_running, struct task_struct *p)
{
	struct task_ctx *task = task_ctx(p);
	struct scheduler_policy_running_action action;
	struct scheduler_policy_observation observation;
	u32 cpu = scx_bpf_task_cpu(p), *load;
	u64 now = bpf_ktime_get_ns();
	if (!task)
		return;
	/* Migration can suppress the quiescent/runnable notification pair. */
	finish_pending(p, task, true);
	if (scheduler_policy_vtime_before(vtime_now,
					 student_queue_position(&task->policy.queue)))
		vtime_now = student_queue_position(&task->policy.queue);
	task->sleeping = false;
	task->started_at_ns = now;
	task->capacity = scx_bpf_cpuperf_cap(cpu);

	struct cpu_current *ccurr = bpf_map_lookup_elem(&cpu_current, &cpu);
	if (ccurr) {
		ccurr->busy = 1;
		ccurr->position = student_queue_position(&task->policy.queue);
		ccurr->weight = p->scx.weight;
		ccurr->capacity = task->capacity;
		ccurr->started_at_ns = now;
	}

	action = scheduler_policy_running(&task->policy, now);
	if (action.cpuperf > SCHEDULER_POLICY_SCALE) {
		stat_add(LAB3_STAT_INVALID, 1);
		action.cpuperf = SCHEDULER_POLICY_SCALE;
	}
	scx_bpf_cpuperf_set(cpu, action.cpuperf);
	observation = scheduler_policy_observe(&task->policy, now);
	if (observation.demand > SCHEDULER_POLICY_SCALE ||
	    observation.execution > SCHEDULER_POLICY_SCALE)
		stat_add(LAB3_STAT_INVALID, 1);
	if (observation.demand > SCHEDULER_POLICY_SCALE)
		observation.demand = SCHEDULER_POLICY_SCALE;
	load = bpf_map_lookup_elem(&cpu_load, &cpu);
	if (load)
		*load = observation.demand;
	stat_add(LAB3_STAT_RUNNING, 1);
}
void BPF_STRUCT_OPS(lab3_stopping, struct task_struct *p, bool runnable)
{
	struct task_ctx *task = task_ctx(p);
	u64 now = bpf_ktime_get_ns(), elapsed, service;
	u32 cpu = scx_bpf_task_cpu(p), *load;
	if (!task || !task->started_at_ns)
		return;
	elapsed = now - task->started_at_ns;
	/* The interface bounds one service sample to one second. A longer execution
  * interval indicates a broken scheduler or guest and fails the live check. */
	if (elapsed > SCHEDULER_POLICY_MAX_SERVICE_NS) {
		stat_add(LAB3_STAT_INVALID, 1);
		elapsed = SCHEDULER_POLICY_MAX_SERVICE_NS;
	}
	service = scheduler_policy_service(elapsed, task->capacity);
	task->started_at_ns = 0;
	load = bpf_map_lookup_elem(&cpu_load, &cpu);
	if (load)
		*load = 0;
	struct cpu_current *ccurr = bpf_map_lookup_elem(&cpu_current, &cpu);
	if (ccurr) ccurr->busy = 0;
	if (runnable) {
		finish_stopping(p, task, now, service, p->scx.weight, true);
	} else {
		task->pending_stop_ns = now;
		task->pending_service_ns = service;
		task->pending_weight = p->scx.weight;
		task->pending_stop = true;
	}
}
void BPF_STRUCT_OPS(lab3_runnable, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *task = task_ctx(p);
	if (!task)
		return;
	finish_pending(p, task, true);
	/* Carry only the preceding blocking run's discount across one real sleep.
  * Attribute changes preserve the task's queue position and accumulated debt. */
	if (task->sleeping) {
		student_queue_wake(&task->policy.queue, vtime_now);
		scx_bpf_task_set_dsq_vtime(p, student_queue_position(&task->policy.queue));
		task->sleeping = false;
	}
	scheduler_policy_runnable(&task->policy, bpf_ktime_get_ns());
}
void BPF_STRUCT_OPS(lab3_quiescent, struct task_struct *p, u64 deq_flags)
{
	struct task_ctx *task = task_ctx(p);
	bool sleeping = deq_flags & SCX_DEQ_SLEEP;
	if (!task)
		return;
	finish_pending(p, task, !sleeping);
	if (sleeping) {
		task->sleeping = true;
		scheduler_policy_quiescent(&task->policy, bpf_ktime_get_ns());
	}
}
s32 BPF_STRUCT_OPS(lab3_init_task, struct task_struct *p,
		   struct scx_init_task_args *args)
{
	struct task_ctx *task = bpf_task_storage_get(
		&task_ctx_stor, p, 0, BPF_LOCAL_STORAGE_GET_F_CREATE);
	if (!task)
		return -ENOMEM;
	scheduler_policy_init(&task->policy, bpf_ktime_get_ns());
	task->started_at_ns = 0;
	task->pending_stop = false;
	task->sleeping = true;
	return 0;
}
void BPF_STRUCT_OPS(lab3_enable, struct task_struct *p)
{
	struct task_ctx *task = task_ctx(p);
	if (!task)
		return;
	student_queue_init(&task->policy.queue, vtime_now);
	scx_bpf_task_set_dsq_vtime(p, student_queue_position(&task->policy.queue));
}
s32 BPF_STRUCT_OPS_SLEEPABLE(lab3_init)
{
	if (scx_bpf_nr_cpu_ids() > SCHEDULER_POLICY_MAX_CPUS)
		return -E2BIG;
	return scx_bpf_create_dsq(SHARED_DSQ, -1);
}
void BPF_STRUCT_OPS(lab3_exit, struct scx_exit_info *ei)
{
	UEI_RECORD(uei, ei);
}
SCX_OPS_DEFINE(
	lab3_ops, .select_cpu = (void *)lab3_select_cpu,
	.enqueue = (void *)lab3_enqueue, .dispatch = (void *)lab3_dispatch,
	.runnable = (void *)lab3_runnable, .quiescent = (void *)lab3_quiescent,
	.running = (void *)lab3_running, .stopping = (void *)lab3_stopping,
	.init_task = (void *)lab3_init_task, .enable = (void *)lab3_enable,
	.init = (void *)lab3_init, .exit = (void *)lab3_exit, .name = "lab3_aless_nopreempt");
