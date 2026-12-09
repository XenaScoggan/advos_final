/* a first version of our custom scheduler, based on the scx_simple example found in the kernel source code*/
//other example in the kernel source code such as https://github.com/torvalds/linux/blob/master/tools/sched_ext/scx_flatcg.bpf.c were used to understand some functionalities.

//for now this is static partition: BE tasks remain in be cpus, LC tasks remain in lc cpus. Modify to dynamic partition in the future. This would be done through varying the type of task on the cpu (changing on_cpu values), accounting for the  needs of the be and lc tasks during runtime.

#include <scx/common.bpf.h>

char _license[] SEC("license") = "GPL";

//these two variables are given by the loader, they specify the id given to the be groups and the number of cpus dedicated to the lc task
const volatile u64 be_cgrp_id;
const volatile u64 lc_cgrp_id;
const volatile u64 other_cgrp_id;
const volatile u32 nr_lc_cpus;
//when true, idle LC cpus may run BE tasks for short slices; they are preempted the moment LC work is waiting (work conservation)
const volatile bool borrow_be = true;
volatile u32 nr_be_cpus;
//global vtime
static u64 vtime_now;
UEI_DEFINE(uei);

//may need to change this value according to what we are running on
#define MAX_CPUS 1024

//values representing the type of task. In the on_CPU array, the value for each key is one or the other (and is u8 as either 0 or 1)
#define TASK_LC 0
#define TASK_BE 1
#define TASK_OTHER 2

//two separate queues for the LC and BE tasks
#define LC_DSQ 0
#define BE_DSQ 1
#define OTHER_DSQ 2

//number of buckets for the histogram (WHY CHOOSE THIS VALUES?)
#define NR_BUCKETS 64

//https://lwn.net/Articles/925371/ used to justify this choice
//WHY CHOOSE THESE VALUES?
//longer chunk of time for BE tasks to avoid context switches, however, 
#define LC_SLICE_NS (2 * 1000 * 1000ULL)
#define BE_SLICE_NS (4 * 1000 * 1000ULL)
//slice of a BE task running on a cpu currently classed LC (borrowed)
#define BORROW_SLICE_NS (500 * 1000ULL)

//vtime for each task on the cpus
static u64 cur_vtime[MAX_CPUS];

u64 slice_at_start[MAX_CPUS];

//class of the task currently running on each cpu (TASK_OTHER when idle / not BE or LC). Used to find BE tasks to preempt on LC cpus
static u8 run_cls[MAX_CPUS];

//this struct records for each simple_select_cpu or simple_enqueue, respectively how many times a tasks got put on the local DSQ directly or got enqueued in global DSQ.
struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __uint(key_size, sizeof(u32));
  __uint(value_size, sizeof(u64));
  __uint(max_entries, 4); /* [LC_DSQ, BE_DSQ, OTHER_DSQ, local] */
} stats SEC(".maps");

static void stat_inc(u32 idx) {
  u64 *cnt_p = bpf_map_lookup_elem(&stats, &idx);
  if (cnt_p)
    (*cnt_p)++;
}

//may need to change this value according to what we are running on
#define MAX_PROCESSES 1024 //(WHIY THIS CHOICE?) depends on size of experiment

//for each CPU, we map the CPU value (key) to the type of tasks it is current running (either lc or be)
struct {
  //generic array type for BPF
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __uint(key_size, sizeof(u32));
  __uint(value_size, sizeof(u8));
  __uint(max_entries, MAX_CPUS);
} on_CPU SEC(".maps");

//we use this map to register timestamps of when a task was runnable
//this map is according PID -> timestamp, so we use a hash map rather than array (dynamic like processes, unlike CPU)
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(key_size, sizeof(u32));
  __uint(value_size, sizeof(u64));
  __uint(max_entries, MAX_PROCESSES);
} last_runnable SEC(".maps");


//histogram of latency, gets updated everytime we poll for latency. In the meantime, latency measurements get added to the histogram whenever a task wakes and placed in respective bucket
struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __uint(key_size, sizeof(u32));
  __uint(value_size, sizeof(u64));
  __uint(max_entries, NR_BUCKETS);
} latency_hist SEC(".maps");


//return the class of the given CPU, either LC, BE or Other
static u8 cpu_class(s32 cpu){
  u32 c = cpu;
  //bpf_map_lookup_elem : looks up the key c, returns value (which is either TASK_BE or TASK_LC)
  //https://docs.ebpf.io/linux/helper-function/bpf_map_lookup_elem/
  u8 *cls = bpf_map_lookup_elem(&on_CPU, &c);
  //if no class found for this cpu, it is of type other
  return cls ? *cls : TASK_OTHER;
}


//returns the class of the particular task
/*static u8 task_class(struct task_struct *p) {
  //bpf help function that find the cgroup for task p
  struct cgroup *cgrp = scx_bpf_task_cgroup(p);
  
  //the path cgrp->kn->id contains the id of the cgrp we just got. 
  //BPF_CORE_READ shortens this writing (explained by claude)
  u64 id = BPF_CORE_READ(cgrp, kn, id);
  //https://docs.ebpf.io/linux/kfuncs/bpf_cgroup_release/, example use in scx_flatcg
  //must be used to release cgroup once we are done with it
  bpf_cgroup_release(cgrp);
  
  if (id == be_cgrp_id) return TASK_BE;
  if (id == lc_cgrp_id) return TASK_LC;
  return TASK_OTHER;
}*/
static u8 task_class(struct task_struct *p) {
  u64 id = BPF_CORE_READ(p, cgroups, dfl_cgrp, kn, id);
  if (id == be_cgrp_id) return TASK_BE;
  if (id == lc_cgrp_id) return TASK_LC;
  return TASK_OTHER;
}

//return slice for the task type
//other class has LC slice size
static inline u64 slice_for(u8 cls) {
  return cls == TASK_BE ? BE_SLICE_NS : LC_SLICE_NS;
}


//modified from select_simple : we no longer use scx_bpf_select_cpu_dfl as the default selection of idle cpu. Instead, we select according to if the cpu is be or lc.
static s32 select_idle_cpu(struct task_struct *p, s32 prev_cpu, u8 cls) {
        
  //gets the number of valid cpu ids. Suggested by claude
  s32 nr = scx_bpf_nr_cpu_ids();
  s32 cpu;
  //checks if the prev_cpu is idle, if it corresponds to the task, and if the affinity is correct
  //Claude suggested the appropriate helper functions that I needed to perform this
  //we want to take the previous cpu first to encourage locality when possible
  //p->cpus_ptr contains the affinity of task p.
  if (cpu_class(prev_cpu) == cls &&
      bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr) &&
      scx_bpf_test_and_clear_cpu_idle(prev_cpu)) {
    return prev_cpu;
  }
  
    //bpf for loop that make iterations easier
  //find any other cpu which is in the affinity, which has the correct associated task (be or lc), and which is idle. We return -1 is none was found
  bpf_for(cpu, 0, nr) {
    if (cpu_class(cpu) != cls || !bpf_cpumask_test_cpu(cpu, p->cpus_ptr))
      continue;
    if (scx_bpf_test_and_clear_cpu_idle(cpu))
      return cpu;
  }
  return -1;
}


//an LC task is waiting and no LC cpu is idle: kick an LC-classed cpu that is running a BE task (a cpu that was just flipped BE->LC, or a borrowing one).
//without this, a flipped cpu keeps running its BE task for the whole slice, which was the source of the multi-ms p99 spikes
static bool preempt_be_on_lc(struct task_struct *p, s32 prev_cpu) {
  s32 nr = scx_bpf_nr_cpu_ids();
  s32 cpu;
  if (prev_cpu >= 0 && cpu_class(prev_cpu) == TASK_LC &&
      run_cls[prev_cpu & (MAX_CPUS - 1)] == TASK_BE &&
      bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr)) {
    scx_bpf_kick_cpu(prev_cpu, SCX_KICK_PREEMPT);
    return true;
  }
  bpf_for(cpu, 0, nr) {
    if (cpu_class(cpu) != TASK_LC || run_cls[cpu & (MAX_CPUS - 1)] != TASK_BE ||
        !bpf_cpumask_test_cpu(cpu, p->cpus_ptr))
      continue;
    scx_bpf_kick_cpu(cpu, SCX_KICK_PREEMPT);
    return true;
  }
  return false;
}

//the default select is now split into: first finding a CPU which is idle, if not present, put in queue of the prev_cpu (this should be improved upon, we could try the placement algorithm of lab 3?)
//same parameters as in simple_select, and also returns the selected cpu

//this is a placement hint, when the cpu is not idle, enqueue is the one that makes the actual placement
//if insert is used, enqueue is overrided and it does make the placement
s32 BPF_STRUCT_OPS(select_cpu, struct task_struct *p, s32 prev_cpu, u64 wake_flags) {
  u8 cls = task_class(p);
  s32 cpu;
  if (cls == TASK_OTHER) {
    bool is_idle = false;
    //built in select, insert directly into local dsq if idle
    cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
    if (is_idle) {
      stat_inc(2);
      scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, slice_for(cls), 0);
    }
    return cpu;
  }
    
  
  //a task pinned to a single cpu (for example per cpu kthreads) must stay there, whatever the class of that cpu is
  if (p->nr_cpus_allowed == 1) {
    if (scx_bpf_test_and_clear_cpu_idle(prev_cpu)) {
      stat_inc(2);
      scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, slice_for(cpu_class(prev_cpu)), 0);
    }
    return prev_cpu;
  }
  
  //find either prev cpu, or another idle, or shortest queue
  //sets cpu to -1 if not found
  cpu = select_idle_cpu(p, prev_cpu, cls);

  //only a direct insert if cpu is idle
  if (cpu >= 0) {
    //added to the local dsq, increments stat as in simple
    //same insert procedure as in simple, once the cpu is found. Enqueue is skipped(see sched_ext overview)
    stat_inc(2);
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, slice_for(cls), 0);
    
    return cpu;
  } 
    //if no idle cpu was found for the associated class, we place on the DSQ of its corresponding class, and we give hint of prev_cpu as this would avoid a migration
  return prev_cpu;
}


//runs if there is no idle CPU
void BPF_STRUCT_OPS(custom_enqueue, struct task_struct *p, u64 enq_flags) {
  //one issue that can occur: a task has an affinity corresponding only to CPUs that are of a different task from that task
  //first check if all cpus are allowed, then this should not be an issue
  u8 cls;
  s32 cpu;
  //get the task's vtime
  u64 vtime = p->scx.dsq_vtime;

  //pinned task: it goes to the local queue of its cpu, bypassing the class DSQs
  if (p->nr_cpus_allowed == 1) {
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, slice_for(cpu_class(scx_bpf_task_cpu(p))), enq_flags);
    return;
  }
  
  cls = task_class(p);
  
  /*
    * Limit the amount of budget that an idling task can accumulate
    * to one slice.
    */
  //vtime corresponds to credit that a tasks receive, when it is lower, it has an advantage. To prevent tasks from accumulate much of this advantage, it can only be one slice behind (a slice is the max time a task can run before kernel takes back CPU)
  if (time_before(vtime, vtime_now - slice_for(cls)))
    vtime = vtime_now - slice_for(cls);
    //increment the global LC or BE dsq, depending on which queue we chose
  stat_inc(cls);
  //insert according to vtime, this allows for fairer scheduling
  //we place in the appropriate dsq according to class
  scx_bpf_dsq_insert_vtime(p, cls, slice_for(cls), vtime, enq_flags);
  //if available, first try waking an idle cpu of the class, it will take the task from the DSQ into local dsq
  cpu = select_idle_cpu(p,scx_bpf_task_cpu(p), cls);
  if (cpu >= 0) {
    scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
    return;
  }
  
  //BE task and no idle BE cpu: wake an idle LC cpu to borrow it (it will be preempted as soon as LC work arrives)
  if (cls == TASK_BE) {
    if (borrow_be) {
      cpu = select_idle_cpu(p, scx_bpf_task_cpu(p), TASK_LC);
      if (cpu >= 0)
        scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
    }
    return;
  }

  //LC task, every LC cpu busy: first reclaim an LC cpu that is running BE work
  if (cls == TASK_LC && preempt_be_on_lc(p, scx_bpf_task_cpu(p)))
    return;

  cpu = scx_bpf_task_cpu(p);
  //a waking lc task can preempt the running one if it is more urgent. be tasks do not preempt, as they are less urgent for latency
  //this was missing from simple_scx
  //kick triggers the reschedule. 
  if (cls != TASK_BE && (enq_flags & SCX_ENQ_WAKEUP) && cpu_class(cpu) == cls &&
    time_before(vtime, cur_vtime[cpu & (MAX_CPUS - 1)])) {
    scx_bpf_kick_cpu(cpu, SCX_KICK_PREEMPT);
  }
    return;
}

//when a cpu can do so, this is called, and it takes from the DSQ of its class, to its local queue
void BPF_STRUCT_OPS(custom_dispatch, s32 cpu, struct task_struct *prev)
{
  //static partition: a cpu only consumes from the DSQ of its own class, no need to look at other cpus
  u8 cls = cpu_class(cpu);
  if (cls == TASK_LC) {
    if (scx_bpf_dsq_move_to_local(LC_DSQ, 0))
      return;
    //drain from the other DSQ if there is nothing on LC. Also take from BE if there are no BE DSQ enabled to avoid triggering watchdog
    if (scx_bpf_dsq_move_to_local(OTHER_DSQ, 0))
      return;
    //idle LC cpu: borrow it for BE work (or drain BE if there are no BE cpus, to avoid the watchdog)
    if (borrow_be || nr_be_cpus == 0)
      scx_bpf_dsq_move_to_local(BE_DSQ, 0);
    return;
  }

  if (scx_bpf_dsq_move_to_local(OTHER_DSQ, 0))
    return;
  if (cls == TASK_BE)
    scx_bpf_dsq_move_to_local(BE_DSQ, 0);
}

//when the task starts running, this is called. In non-fifo mode, it will update the vtime to the running task's vtime
void BPF_STRUCT_OPS(custom_running, struct task_struct *p) {
  /*
   * Global vtime always progresses forward as tasks start executing. The
   * test and update can be performed concurrently from multiple CPUs and
   * thus racy. Any error should be contained and temporary. Let's just
   * live with it.
   */
   //we need the current time for the cpu currently running, so we add this also
  u32 me = bpf_get_smp_processor_id() & (MAX_CPUS - 1);
  u8 pcls = task_class(p);
  run_cls[me] = pcls;
  //a BE task on a cpu classed LC only gets a short slice
  if (pcls == TASK_BE && cpu_class(me) == TASK_LC)
    p->scx.slice = BORROW_SLICE_NS;
  cur_vtime[bpf_get_smp_processor_id() & (MAX_CPUS - 1)] = p->scx.dsq_vtime;
  slice_at_start[bpf_get_smp_processor_id() & (MAX_CPUS - 1)] = p->scx.slice;
  if (time_before(vtime_now, p->scx.dsq_vtime))
    vtime_now = p->scx.dsq_vtime;
    
  //tasks that are be are ignored and never placed in the histogram
  if (task_class(p) != TASK_LC)
    return;
    
  u32 pid = p->pid;
  u64 now = bpf_ktime_get_ns();
  
  u64 *start = bpf_map_lookup_elem(&last_runnable, &pid);
  
  //no errors occurred looking up the start
  //latency measures time spent runnable but not running (ie. waiting)
  if (start) {
    u64 latency = now - *start;
    
    u32 bucket = 0;
    
    //count the number of leading zeroes for the 64 bit integer, subtract, and we get our bucket
    //this is faster than finding an interval- We use 32 because it is a power of 2 so we quickly sort into the interval according to number of bits
    //https://distlang.com/blog/histogram-bucket-design-for-latency-metrics/ explains why I decided logarithmic sized buckets instead of linear ones
  if (latency > 0) {
      u64 value = latency;
      while (value > 1) {
          value >>= 1;
          bucket++;
      }
  } 
    //in case we are above the max bucket we gave for latency
    if (bucket >= NR_BUCKETS)
      bucket = NR_BUCKETS - 1;
    //here we should record the latency found
    
    //get pointer to the desired bucket, sync_fetch_and_add is bpf function that add 1 to the value pointed to
    __u64 *count = bpf_map_lookup_elem(&latency_hist, &bucket);
    
    if (count)
      __sync_fetch_and_add(count, 1);
    
    //once we are done, we measured the total difference of the task between being runnable and running (ie. the total time waiting) so it should be deleted as we are now running
    bpf_map_delete_elem(&last_runnable, &pid);
  }
}

//called whenever a task stops to charge it by updating its vtime
void BPF_STRUCT_OPS(custom_stopping, struct task_struct *p, bool runnable) {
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
  u32 cpu = bpf_get_smp_processor_id() & (MAX_CPUS - 1);
  run_cls[cpu] = TASK_OTHER;
  u64 start = slice_at_start[cpu];
  u64 used = start > p->scx.slice ? start - p->scx.slice : 0;
  u64 delta = scale_by_task_weight_inverse(p, used);
  
  //increment the dsq vtime in order to charge for the run it just finished
  scx_bpf_task_set_dsq_vtime(p, p->scx.dsq_vtime + delta);
}

//every tick: a BE task sitting on a cpu that is now LC (flipped by the controller) yields as soon as LC work is queued
void BPF_STRUCT_OPS(custom_tick, struct task_struct *p) {
  u32 cpu = bpf_get_smp_processor_id();
  if (cpu_class(cpu) == TASK_LC && task_class(p) == TASK_BE &&
      scx_bpf_dsq_nr_queued(LC_DSQ) > 0)
    p->scx.slice = 0;
}

//called when a task joins the scheduler, its vtime must be set to the current global vtime
void BPF_STRUCT_OPS(custom_enable, struct task_struct *p) {
  scx_bpf_task_set_dsq_vtime(p, vtime_now);
}


//BPF_STRUCT_OPS_SLEEPABLE marks the function as sleepable
//this task only run once to initialize the scheduler
s32 BPF_STRUCT_OPS_SLEEPABLE(custom_init) {
  s32 nr = scx_bpf_nr_cpu_ids();
  int ret;
  
  //we check during init that the values given by the loader are valid. For example:
  if (nr_lc_cpus == 0 || nr_lc_cpus >= nr) {
    scx_bpf_error("nr_lc_cpus=%u must be in [1, %d)", nr_lc_cpus, nr - 1);
    return -EINVAL;
  }

//create dsq for each class
  ret = scx_bpf_create_dsq(LC_DSQ, -1);
  if (ret) {
    scx_bpf_error("failed to create LC DSQ (%d)", ret);
    return ret;
  }
  ret = scx_bpf_create_dsq(BE_DSQ, -1);
  if (ret) {
    scx_bpf_error("failed to create BE DSQ (%d)", ret);
    return ret;
  }
  
  ret = scx_bpf_create_dsq(OTHER_DSQ, -1);
  if (ret) {
    scx_bpf_error("failed to create OTHER DSQ (%d)", ret);
    return ret;
  }
  
  s32 cpu_2;
  //before starting, we also set the map of CPU and what type of class is run on each
  bpf_for(cpu_2, 0, nr) {
    u32 c = cpu_2;
    //the frst nr_lc cpus are set to lc, others are for be, this is done by the loader.
    u8 class_type = TASK_OTHER;
    bpf_map_update_elem(&on_CPU, &c, &class_type, BPF_ANY);
  }

  return 0;
}

//exits and returns info
void BPF_STRUCT_OPS(custom_exit, struct scx_exit_info *ei) {
  UEI_RECORD(uei, ei);
}

//we add a runnable structure compared to the simple scheduler, this poles for timestamps and will allow to measure latency
void BPF_STRUCT_OPS(custom_runnable, struct task_struct *p, u64 enq_flags) {
  //since we are only polling latency for LC tasks, we do not need the timestamps for be tasks
  if (task_class(p) != TASK_LC)
    return;
  __u32 pid = p->pid;
  __u64 now = bpf_ktime_get_ns();
  
  bpf_map_update_elem(&last_runnable, &pid, &now, BPF_ANY);
}

//associates all of the functions to kernel callbacks. The kernel can now run the policy
//https://www.techveda.live/2025/09/16/the-sched_ext-architecture/ for a good description of sched_ext framework
SCX_OPS_DEFINE(heracles_ops, .select_cpu = (void *)select_cpu,
               .enqueue = (void *)custom_enqueue,
               .dispatch = (void *)custom_dispatch,
               .running = (void *)custom_running,
               .tick = (void *)custom_tick,
               .runnable = (void *)custom_runnable,
               .stopping = (void *)custom_stopping,
               .enable = (void *)custom_enable, .init = (void *)custom_init,
               .exit = (void *)custom_exit, .name = "heracles");
