/* a first version of our custom scheduler, based on the scx_simple example found in the kernel source code*/
//other example in the kernel source code such as https://github.com/torvalds/linux/blob/master/tools/sched_ext/scx_flatcg.bpf.c were used to understand some functionalities.

//for now this is static partition: BE tasks remain in be cpus, LC tasks remain in lc cpus. Modify to dynamic partition in the future. This would be done through varying the type of task on the cpu (changing on_cpu values), accounting for the  needs of the be and lc tasks during runtime.

#include <scx/common.bpf.h>

char _license[] SEC("license") = "GPL";

const volatile bool fifo_sched;

//these two variables are given by the loader, they specify the id given to the be groups and the number of cpus dedicated to the lc task
const volatile u64 be_cgrp_id;
const volatile u32 nr_lc_cpus;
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
 
 //small change made, necessary for the dispatching
 //like the simple example, GLOBAL and LOCAL can't be used with priority, so we create BE_DSQ and LC_DSQ, which only contain the respective task types
#define BE_DSQ 1;
#define LC_DSQ 0;

//values representing the type of task. In the on_CPU array, the value for each key is one or the other (and is u8 as either 0 or 1)
#define TASK_LC 0
#define TASK_BE 1

//number of buckets to set the histogram in. Number can be changed for more precision
#define NR_BUCKETS 32


//this struct records for each simple_select_cpu or simple_enqueue, respectively how many times a tasks got put on the local DSQ directly or got enqueued in global DSQ.
struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __uint(key_size, sizeof(u32));
  __uint(value_size, sizeof(u64));
  __uint(max_entries, 3); /* [LC_DSQ, BED_DSQ, local] */
} stats SEC(".maps");

static void stat_inc(u32 idx) {
  u64 *cnt_p = bpf_map_lookup_elem(&stats, &idx);
  if (cnt_p)
    (*cnt_p)++;
}

//may need to change this value according to what we are running on
#define MAX_CPUS 1024
#define MAX_PROCESSES 1024 //tbd, depends on size of experiment
//for each CPU, we map the CPU value (key) to the type of tasks it is current running (either lc or be)
struct {
  //generic array type for BPF
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __uint(key_size, sizeof(u32));
  __uint(value_size, sizeof(u8))
  __uint(max_entries, MAX_CPUS);
} on_CPU SEC(".maps");

//we use this map to register timestamps of when a task was runnable
//this map is according PID -> timestamp, so we use a hash map rather than array (dynamic like processes, unlike CPU)
struct {
  __uint(type, BPF_MAP_TYPE_HASH);
  __uint(key_size, sizeof(u32));
  __uint(value_size, sizeof(u64))
  __uint(max_entries, MAX_PROCESSES);
} last_runnable SEC(".maps");


//histogram of latency, gets updated everytime we poll for latency. In the meantime, latency measurements get added to the histogram whenever a task wakes and placed in respective bucket
struct {
  __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
  __uint(key_size, sizeof(u32));
  __uint(value_size, sizeof(u64))
  __uint(max_entries, NR_BUCKETS);
} latency_hist SEC(".maps");



//return whether the CPU given by the id cpu, is running be. 
//sched_ext uses s32 to represent cpu id.
static bool cpu_is_be(s32 cpu) {
  u32 c = cpu;
  //bpf_map_lookup_elem : looks up the key c, returns value (which is either TASK_BE or TASK_LC)
  //https://docs.ebpf.io/linux/helper-function/bpf_map_lookup_elem/
  u8 *current_task = bpf_map_lookup_elem(&cpu_owner, &c);
  //check first if the lookup failed (in which case we have a NULL pointer and current_task will return false), then if the task is TASK_BE.
  return current_task &&  *current_task == TASK_BE;
}


//check for a task p, whether its cgroup is returns the associated lc or be class
static bool task_is_be(struct task_struct *p) {
  //bpf help function that find the cgroup for task p
  struct cgroup *cgrp = scx_bpf_task_cgroup(p);
  bool be;
  
  //the path cgrp->kn->id contains the id of the cgrp we just got. 
  //BPF_CORE_READ shortens this writing (explained by claude)
  be = BPF_CORE_READ(cgrp, kn, id) == be_cgrp_id;
  
  //https://docs.ebpf.io/linux/kfuncs/bpf_cgroup_release/, example use in scx_flatcg
  //must be used to release cgroup once we are done with it
  bpf_cgroup_release(cgrp);
  
  return be;
}


//modified from select_simple : we no longer use scx_bpf_select_cpu_dfl as the default selection of idle cpu. Instead, we select according to if the cpu is be or lc.
s32 BPF_STRUCT_OPS(select_idle_cpu, struct task_struct *p, s32 prev_cpu,
                   u64 wake_flags) {
        
  //gets the number of valid cpu ids. Suggested by claude
  s32 nr = scx_bpf_nr_cpu_ids();
  
  //checks if the prev_cpu is idle, if it corresponds to the task, and if the affinity is correct
  //Claude suggested the appropriate helper functions that I needed to perform this
  //we want to take the previous cpu first to encourage locality when possible
  //p->cpus_ptr contains the affinity of task p.
  if (cpu_is_be(prev_cpu)) == be && bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr) && scx_bpf_test_and_clear_cpu_idle(prev_cpu))
    return prev_cpu;
    
  //bpf for loop that make iterations easier
  //find any other cpu which is in the affinity, which has the correct associated task (be or lc), and which is idle
  bpf_for(cpu, 0, nr) {
    if (cpu_is_be(cpu)) == be && bpf_cpumask_test_cpu(cpu, p->cpus_ptr) && scx_bpf_test_and_clear_cpu_idle(cpu))
      return cpu;
  }
  //if no idle cpu was found
  return -1;
}

//the default select is now split into: first finding a CPU which is idle, if not present, put in queue of the prev_cpu (this should be improved upon, we could try the placement algorithm of lab 3?)
//same parameters as in simple_select, and also returns the selected cpu

//this is a placement hint, when the cpu is not idle, enqueue is the one that makes the actual placement
//if insert is used, enqueue is overrided and it does make the placement
s32 BPF_STRUCT_OPS(select_cpu, struct task_struct *p, s32 prev_cpu, u64 wake_flags) {
  bool be = task_is_be(p);
  //function defined above. It returns -1 if no idle cpu
  s32 = cpu = pick_idle_cpu(p, prev_cpu, be);
  
  if (cpu >= 0) {
    //added to the local dsq, increments stat as in simple
    //same insert procedure as in simple, once the cpu is found. Enqueue is skipped(see sched_ext overview)
    stat_inc(2);
    scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, SCX_SLICE_DFL, 0);
    
    return cpu;
  } else {
    //when no cpu is idle, reuse the prev_cpu. Note that we reused the design choice of simple_bpf, where we do not insert in the dsq if an idle cpu is selected; otherwise we would not be following vtime priorities
    return prev_cpu;
  }
}


//helper function, used to determine if any of the cpus that we used are permitted given the class of the task. The enqueue function will use this to check, and if there are no allowed cpus, to prevent stalling by never receiving a CPU, we flip the task class so that it can run on the other classe's CPU
static bool has_allowed_cpu(struct task_struct *p, bool be) {
  s32 nr = scx_bpf_nr_cpu_ids();
  
  //if all are allowed there is no way to have an issue to return true immediately
  if (p->nr_cpus_allowed >= nr)
    return true;
    
  //we run through all cpus. If there is one matching the class and in the affinity than we are good
  bpf_for(cpu, 0, nr) {
    if (cpu_is_be(cpu) == be && bpf_cpumask_test_cpu(cpu, p->cpus_ptr))
      return true;
  }
  return false;
}
//runs if there is no idle CPU
void BPF_STRUCT_OPS(custom_enqueue, struct task_struct *p, u64 enq_flags) {
  //one issue that can occur: a task has an affinity corresponding only to CPUs that are of a different task from that task
  //first check if all cpus are allowed, then this should not be an issue
  bool be;
  be = task_is_be(p);
  
  //we flip the class to be (not an actual change, just that we set it to be true that it is in the other class)
  //we then choose the appropriate dispatch queue
  if (!has_allowed_cpu(p, be))
    be != be;
    
  dsq = be ? BE_DSQ : LC_DSQ;
  
  //increment the global LC or BE dsq, depending on which queue we chose
  stat_inc(be);
  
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
  scx_bpf_dsq_insert_vtime(p, dsq, SCX_SLICE_DFL, vtime, enq_flags);
}

//when a cpu can do so, this is called, and a task from the shared dsq is sent to its local dsq to be executed shortly
//however, only take from the dsq that corresponds to the CPU, unlike the simple example
void BPF_STRUCT_OPS(custom_dispatch, s32 cpu, struct task_struct *prev) {
  scx_bpf_dsq_move_to_local(cpu_is_be(cpu) ? BE_DSQ : LS_DSQ, 0);
}

//when the task starts running, this is called. In non-fifo mode, it will update the vtime to the running task's vtime
void BPF_STRUCT_OPS(custom_running, struct task_struct *p) {
  /*
   * Global vtime always progresses forward as tasks start executing. The
   * test and update can be performed concurrently from multiple CPUs and
   * thus racy. Any error should be contained and temporary. Let's just
   * live with it.
   */
  if (time_before(vtime_now, p->scx.dsq_vtime))
    vtime_now = p->scx.dsq_vtime;
    
  //tasks that are be are ignored and never placed in the histogram
  if (task_is_be(p))
    return;
    
  __u32 pid = p->pid;
  __u64 now = bpf_ktime_get_ns();
  
  __u64 *start = bpf_map_lookup_elem(&last_runnable, &pid);
  
  //no errors occurred looking up the start
  //latency measures time spent runnable but not running (ie. waiting)
  if (start) {
    __u64 latency = now - *start;
    
    _u32 bucket = 0;
    
    //count the number of leading zeroes for the 64 bit integer, subtract, and we get our bucket
    //this is faster than finding an interval- We use 32 because it is a power of 2 so we quickly sort into the interval according to number of bits
    //https://distlang.com/blog/histogram-bucket-design-for-latency-metrics/ explains why I decided logarithmic sized buckets instead of linear ones
    if (latency > 0)
      bucket = 63 - __builtin_clzll(latency);
    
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
  u64 delta = scale_by_task_weight_inverse(p, SCX_SLICE_DFL - p->scx.slice);

  //increment the dsq vtime in order to charge for the run it just finished
  scx_bpf_task_set_dsq_vtime(p, p->scx.dsq_vtime + delta);
}

//called when a task joins the scheduler, its vtime must be set to the current global vtime
void BPF_STRUCT_OPS(custom_enable, struct task_struct *p) {
  scx_bpf_task_set_dsq_vtime(p, vtime_now);
}

//BPF_STRUCT_OPS_SLEEPABLE marks the function as sleepable
//this task only run once to initialize the scheduler
s32 BPF_STRUCT_OPS_SLEEPABLE(simple_init) {
  s32 nr = scx_bpf_nr_cpu_ids();
  int ret;
  
  //we check during init that the values given by the loader are valid. For example:
  if (nr_lc_cpus == 0 || nr_lc_cpus >= nr) {
    scx_bpf_error("nr_lc_cpus=%u must be in [1, %d)", nr_lc_cpus, nr - 1);
    return -EINVAL;
  }


  //allocation of dsq is done using GFP_KERNEL, so the task may sleep
  ret = scx_bpf_create_dsq(LC_DSQ, -1);
  if (ret) {
    scx_bpf_error("failed to create LC DSQ %d (%d)", LC_DSQ, ret);
    return ret;
  }
  
  //allocation of dsq is done using GFP_KERNEL, so the task may sleep
  ret = scx_bpf_create_dsq(BE_DSQ, -1);
  if (ret) {
    scx_bpf_error("failed to create BE DSQ %d (%d)", BE_DSQ, ret);
    return ret;
  }
  
  //before starting, we also set the map of CPU and what type of class is run on each
  
  bpf_for(cpu, 0, nr) {
    u32 c = cpu;
    //the frst nr_lc cpus are set to lc, others are for be
    u8 class_type = c < nr_lc_cpus ? TASK_LC : TASK_BE;
    bpf_map_update_elem(&on_CPU, &c, &owner, BPF_ANY)
  }

  return 0;
}

//exits and returns info
void BPF_STRUCT_OPS(simple_exit, struct scx_exit_info *ei) {
  UEI_RECORD(uei, ei);
}

//we add a runnable structure compared to the simple scheduler, this poles for timestamps and will allow to measure latency
void BPF_STRUCT_OPS(custom_runnable, struct task_struct *p, u64 enq_flags) {
  //since we are only polling latency for LC tasks, we do not need the timestamps for be tasks
  if (task_is_be(p))
    return;
  __u32 pid = p->pid;
  __u64 now = bpf_ktime_get_ns();
  
  bpf_map_update_elem(&last_runnable, &pid, &now, BPF_ANY);
}

//associates all of the functions to kernel callbacks. The kernel can now run the policy
//https://www.techveda.live/2025/09/16/the-sched_ext-architecture/ for a good description of sched_ext framework
SCX_OPS_DEFINE(simple_ops, .select_cpu = (void *)simple_select_cpu,
               .enqueue = (void *)custom_enqueue,
               .dispatch = (void *)custom_dispatch,
               .running = (void *)custom_running,
               .runnable = (void *)custom_runnable,
               .stopping = (void *)custom_stopping,
               .enable = (void *)custom_enable, .init = (void *)simple_init,
               .exit = (void *)custom_exit, .name = "simple");
