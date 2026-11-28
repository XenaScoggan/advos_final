/* SPDX-License-Identifier: GPL-2.0 */
/*
 * A simple scheduler.
 *
 * By default, it operates as a simple global weighted vtime scheduler and can
 * be switched to FIFO scheduling. It also demonstrates the following niceties.
 *
 * - Statistics tracking how many tasks are queued to local and global dsq's.
 * - Termination notification for userspace.
 *
 * While very simple, this scheduler should work reasonably well on CPUs with a
 * uniform L3 cache topology. While preemption is not implemented, the fact that
 * the scheduling queue is shared across all CPUs means that whatever is at the
 * front of the queue is likely to be executed fairly quickly given enough
 * number of CPUs. The FIFO scheduling mode may be beneficial to some workloads
 * but comes with the usual problems with FIFO scheduling where saturating
 * threads can easily drown out interactive ones.
 *
 * Copyright (c) 2022 Meta Platforms, Inc. and affiliates.
 * Copyright (c) 2022 Tejun Heo <tj@kernel.org>
 * Copyright (c) 2022 David Vernet <dvernet@meta.com>
 */
#include <scx/common.bpf.h>

char _license[] SEC("license") = "GPL";

const volatile bool fifo_sched;


//global vtime
static u64 vtime_now;
UEI_DEFINE(uei);

/*
 * Built-in DSQs such as SCX_DSQ_GLOBAL cannot be used as priority queues
 * (meaning, cannot be dispatched to with scx_bpf_dsq_insert_vtime()). We
 * therefore create a separate DSQ with ID 0 that we dispatch to and consume
 * from. If scx_simple only supported global FIFO scheduling, then we could just
 * use SCX_DSQ_GLOBAL.
 */
#define SHARED_DSQ 0


//this struct records for each simple_select_cpu or simple_enqueue, respectively how many times a tasks got put on the local DSQ directly or got engqueued in global DSQ.
//https://docs.kernel.org/bpf/map_array.html 
struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __uint(key_size, sizeof(u32));
  __uint(value_size, sizeof(u64));
  __uint(max_entries, 2); /* [local, global] */
} stats SEC(".maps");

//increment either the local or global by 1
static void stat_inc(u32 idx) {
  u64 *cnt_p = bpf_map_lookup_elem(&stats, &idx);
  if (cnt_p)
    (*cnt_p)++;
}


//use BPF_STRUCT_OPS to indicate a bpf program that the kernel can callback
//this is simple_select_cpu, when there is an idle CPU, it inserts a task 
s32 BPF_STRUCT_OPS(simple_select_cpu, struct task_struct *p, s32 prev_cpu,
                   u64 wake_flags) {
  bool is_idle = false;
  s32 cpu;

  //p is the task, prev_cpu is where it was before, wake_flags, and is_idle receive a true value which indicates whether the return cpu is idle
  //this is the default cpu selection algorithm, our algorithm will need to select a different CPU from the default
  cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
  
  //if returns is_idle, then we can dispatch directly
  if (is_idle) {
    //we can insert a task directly into the local dsq of this cpu since it is idle. We increment the local counter
    stat_inc(0); /* count local queueing */
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, SCX_SLICE_DFL, 0);
  }
  //note that we do not insert when the cpu is not idle, as we would not be account for the vtime priorities
  return cpu;
}

//runs if there is no idle CPU
void BPF_STRUCT_OPS(simple_enqueue, struct task_struct *p, u64 enq_flags) {
  stat_inc(1); /* count global queueing */
  
  
  //if we run the scheduler in fifo mode, we simply directly enqueue in the share dsq the task given
  if (fifo_sched) {
    scx_bpf_dsq_insert(p, SHARED_DSQ, SCX_SLICE_DFL, enq_flags);
  } else {
    //get the task's vtime
    u64 vtime = p->scx.dsq_vtime;

    /*
     * Limit the amount of budget that an idling task can accumulate
     * to one slice.
     */
    //vtime corresponds to credit that a tasks receive, when it is lower, it has an advantage. To prevent tasks from accumulate much of this advantage, it can only be one slice behind (a slice is the max time a task can run before kernel takes back CPU)
    if (time_before(vtime, vtime_now - SCX_SLICE_DFL))
      vtime = vtime_now - SCX_SLICE_DFL;
    //insert according to vtime, this allows for fairer scheduling
    scx_bpf_dsq_insert_vtime(p, SHARED_DSQ, SCX_SLICE_DFL, vtime, enq_flags);
  }
}

//when a cpu can do so, this is called, and a task from the shared dsq is sent to its local dsq to be executed shortly
void BPF_STRUCT_OPS(simple_dispatch, s32 cpu, struct task_struct *prev) {
  scx_bpf_dsq_move_to_local(SHARED_DSQ, 0);
}

//when the task starts running, this is called. In non-fifo mode, it will update the vtime to the running task's vtime
void BPF_STRUCT_OPS(simple_running, struct task_struct *p) {
  //fifo scheduling completely ignores vtime so needs no updates here
  if (fifo_sched)
    return;

  /*
   * Global vtime always progresses forward as tasks start executing. The
   * test and update can be performed concurrently from multiple CPUs and
   * thus racy. Any error should be contained and temporary. Let's just
   * live with it.
   */
  if (time_before(vtime_now, p->scx.dsq_vtime))
    vtime_now = p->scx.dsq_vtime;
}

//called whenever a task stops to charge it by updating its vtime
void BPF_STRUCT_OPS(simple_stopping, struct task_struct *p, bool runnable) {
  if (fifo_sched)
    return;

  /*
   * Scale the execution time by the inverse of the weight and charge.
   *
   * Note that the default yield implementation yields by setting
   * @p->scx.slice to zero and the following would treat the yielding task
   * as if it has consumed all its slice. If this penalizes yielding tasks
   * too much, determine the execution time by taking explicit timestamps
   * instead of depending on @p->scx.slice.
   */
  //functions with larger weight have smaller delta, so they advance less when charged, allowing more priority
  u64 delta = scale_by_task_weight_inverse(p, SCX_SLICE_DFL - p->scx.slice);

  //increment the dsq vtime in order to charge for the run it just finished
  scx_bpf_task_set_dsq_vtime(p, p->scx.dsq_vtime + delta);
}

//called when a task joins the scheduler, its vtime must be set to the current global vtime
void BPF_STRUCT_OPS(simple_enable, struct task_struct *p) {
  scx_bpf_task_set_dsq_vtime(p, vtime_now);
}

//BPF_STRUCT_OPS_SLEEPABLE marks the function as sleepable
//this task only run once to initialize the scheduler
s32 BPF_STRUCT_OPS_SLEEPABLE(simple_init) {
  int ret;

  //allocation of dsq is done using GFP_KERNEL, so the task may sleep
  ret = scx_bpf_create_dsq(SHARED_DSQ, -1);
  if (ret) {
    scx_bpf_error("failed to create DSQ %d (%d)", SHARED_DSQ, ret);
    return ret;
  }

  return 0;
}

//exits and returns info
void BPF_STRUCT_OPS(simple_exit, struct scx_exit_info *ei) {
  UEI_RECORD(uei, ei);
}

//associates all of the functions to kernel callbacks. The kernel can now run the policy
SCX_OPS_DEFINE(simple_ops, .select_cpu = (void *)simple_select_cpu,
               .enqueue = (void *)simple_enqueue,
               .dispatch = (void *)simple_dispatch,
               .running = (void *)simple_running,
               .stopping = (void *)simple_stopping,
               .enable = (void *)simple_enable, .init = (void *)simple_init,
               .exit = (void *)simple_exit, .name = "simple");
               
               
