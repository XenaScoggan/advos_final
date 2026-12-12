/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2022 Meta Platforms, Inc. and affiliates.
 * Copyright (c) 2022 Tejun Heo <tj@kernel.org>
 * Copyright (c) 2022 David Vernet <dvernet@meta.com>
 */
#include <arpa/inet.h>
#include <assert.h>
#include <bpf/bpf.h>
#include <errno.h>
#include <libgen.h>
#include <netinet/in.h>
#include <scx/common.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "scx_heracles.bpf.skel.h"

#define NR_BUCKETS 64
#define TASK_LC 0
#define TASK_BE 1
#define TASK_OTHER 2

#define MAX_CPUS 1024
#define MAX_TEST_CPUS 256

//parameters from the heracles algorithm
#define LOAD_HI 0.85
#define LOAD_LO 0.80
#define SLACK_GROW 0.10
#define SLACK_SHRINK 0.05

//BE increments its cpus by 1, so starts with 1 once it is enabled
#define MIN_LC_CPUS 2

//heracles does not give a minimum amount of lc cores, could this be interesting to change? See dyn for an implementation that gives a min amount for lc
#define MIN_BE_CPUS 1


// on a slack-triggered violation (slack < SLACK_SHRINK), give LC this many extra CPUs
#define LC_SLACK_BUMP 2

// replace the LC_TARGET_UTIL / LC_SHRINK_UTIL defines with:
#define LC_SPARE 1                 // keep this many LC CPUs above the load-derived need
static double lc_target_util = 0.80;

//needs tuning through experimentation. We try 2.5 ms so that we sample a few times per second so as to not miss samples (feedback file holds p99 for most recent second only)
#define SAMPLE_USEC 250000

const char help_fmt[] =
    "A heracles-inspired sched_ext scheduler.\n"
    "\n"
    "See the top-level comment in .bpf.c for more details.\n"
    "\n"
    "Usage: %s [-f] [-v] [-b CGROUP] [-l N]\n"
    "\n"
    "  -f            Use FIFO scheduling instead of weighted vtime scheduling\n"
    "  -b CGROUP     cgroup dir of the best-effort class (default /sys/fs/cgroup/be)\n"
    "  -l N          CPUs reserved for the latency-critical class\n"
    "  -v            Print libbpf debug messages\n"
    "  -h            Display this help and exit\n";

static bool verbose;
static volatile int exit_req;

//paths to files
static const char *feedback_path;
static const char *be_path = "/sys/fs/cgroup/be";
static const char *lc_path = "/sys/fs/cgroup/lc";
static const char *side_path;

//NEEDS EMPIRICAL TUNING WITH A CHECK USING LINUX_STATIC AND MEMCACHED WITH NO INTERFERENCE, IT IS THE HIGHEST QPS THAT MEMCACHED CAN RECEIVE WITHOUT VIOLATING SLO
static double peak_qps;
//default port, memcached.py sets it as default in the wrapper
static int mc_port = 11211;
static int ctrl_sec = 2; //from heracles, how many times we make a decision to control the cores (NEEDS EMPIRICAL TUNING)
static int n_test;
static int nr_lc_init = -1;

//value from heracles, determined through empirical tuning. We should tune for our own values (NEEDS EMPIRICAL TUNING ON OUR END, PROBABLY TOO LARGE DUE TO THE SMALLER SIZE OF OUR TESTING COMPARED TO HERACLES)
static int cooldown_sec = 2;

static int libbpf_print_fn(enum libbpf_print_level level, const char *format,
                           va_list args) {
  if (level == LIBBPF_DEBUG && !verbose)
    return 0;
  return vfprintf(stderr, format, args);
}

static void sigint_handler(int custom) { exit_req = 1; }

static double now_sec(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

//called to kick all idle CPU: we do this when a CPU class type is switched
//it can then immediately try to pick up work from its new queue
static void kick_idle(void) {
  LIBBPF_OPTS(bpf_test_run_opts, opts);
  if (!g_skel)
    return;
  if (bpf_prog_test_run_opts(bpf_program__fd(g_skel->progs.kick_all_idle),
                             &opts))
    fprintf(stderr, "kick_idle failed\n");
}

static void read_stats(struct scx_heracles *skel, __u64 *stats) {
  int nr_cpus = libbpf_num_possible_cpus();
  assert(nr_cpus > 0);
  __u64 cnts[4][nr_cpus];
  __u32 idx;

  memset(stats, 0, sizeof(stats[0]) * 4);

  for (idx = 0; idx < 4; idx++) {
    int ret, cpu;

    ret = bpf_map_lookup_elem(bpf_map__fd(skel->maps.stats), &idx, cnts[idx]);
    if (ret < 0)
      continue;
    for (cpu = 0; cpu < nr_cpus; cpu++)
      stats[idx] += cnts[idx][cpu];
  }
}

//the cgroup's directory inode number is its id
static __u64 cgroup_id(const char *path)
{
  struct stat st;
  
  if (stat(path, &st)) {
    perror(path);
    exit(1);
  }
  return st.st_ino;
}


//we poll for latency in userspace
//in the end, CPU allocation will be a decision made in userspace; kernel space will make lower level scheduling decisions, userspace decides higher level CPU allocation (this is a design choice on my part)
//for now it computes p95 latency (change to other latency metric perhaps)
//original way I polled for latency, now only diagnostic
/*static __u64 tail_latency(__u64 hist[NR_BUCKETS]) {
  __u64 total = 0;
  
  for (int i = 0; i < NR_BUCKETS; i++)
    //hist[i] is some of latencies that are in ith bucket, for all the cpus
    total += hist[i];
    
  if (total == 0)
    return 0;
  
  //the number which represents  ceil of 95% of the total tasks being measured 
  __u64 target = (__u64)(95 * total / 100) +  (95 * total % 100 != 0);
  
  //we now count the tasks in each bucket until reaching this target value:
  __u64 cumulative = 0;
  
  for (int i = 0; i < NR_BUCKETS; i++) {
    cumulative += hist[i];
    
    if (cumulative >= target) {
      //bitwise shift to the size of the interval (each interval is [2^i, 2^{i + 1}] so shift the bits by i + 1 to get the end of the interval, where 95% of buckets are below.
      return i >= 63 ? ~0ULL : 1ULL << (i + 1);
    }
  }
  return 0;
}*/

//we measure the LC load here
//heracles does not specify what exactly this value is and how they get it, but we assume here it is the number of requests per second that memcached receives
//claude helped explain how to use sockets and TCP ports as I was unfamiliar with the procedure
static int memcached_ops(__u64 *ops) {
  //buf and len stored the reply from memcached
  char buf[16384];
  size_t len = 0;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  
  if (fd < 0)
    return -1;
    
  //give 2ms for read and write on the socket
  struct timeval tv = {.tv_sec = 0, .tv_usec = 200000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    
    //give the appropriate address family and store the memcached address in the name (inet_pton convers into the computer's address into binary form)
  struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(mc_port)};
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  
  //open the connection to the address
  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    close(fd);
    return -1;
  }
  
  //stats command tells memcached to report on itself
  const char *cmd = "stats\r\n";
  if (write(fd, cmd, strlen(cmd)) < 0) {
    close(fd);
    return -1;
  }
  
  buf[0] =0;
  //go through each byte until we reach the END signal, reading stats from memcached
  while (len < sizeof(buf) - 1) {
    ssize_t n = read(fd, buf + len, sizeof(buf) - 1 - len);
    if (n <= 0)
      break;
    len += n;
    buf[len] = 0;
    if (strstr(buf, "END\r\n"))
      break;
  }
  close(fd);
  
  //when you run the stats command in memcached, number of read requests is given in the line cmd_get, number of storage requests given after cmd_set. We search for the buffer we read for these lines
  char *g = strstr(buf, "STAT cmd_get ");
  char *s = strstr(buf, "STAT cmd_set ");
  if (!g || !s)
    return -1;
    
  //by an offset of the title (STAT cmd_get/set), take the string, read as base ten, convert it to unsigned long long and send to the ops pointer. The total number of gets and sets gives us the number of requests. This is the number of requests overall, we will need to convert this into number of requests pèr second
  *ops = strtoull(g + strlen("STAT cmd_get "), NULL, 10) + strtoull(s + strlen("STAT cmd_set "), NULL, 10);
  return 0;
    
}


static __u64 last_seq, win_max_p99, slo_us;
static int win_samples;

//called every 15 seconds by heracles, we made this shorter as we perform smaller scale experiments
//places in pointers the values for p99 latency and slo, and the sequence (gives the id of the update)
static int read_feedback(const char *path, __u64 *seq, __u64 *p99, __u64 *slo) {
  FILE *f = fopen(path, "r");
  if (!f)
    return -1;
  int n = fscanf(f, "%llu %llu %llu", (unsigned long long *)seq, (unsigned long long *)p99, (unsigned long long *)slo);
  fclose(f);
  //if we correctly read 3, we return 0, otherwise we get a -1 (indicates an error with reading)
  return n == 3 ? 0 : -1;
}


//we sample the feedback file several times per second, because it only holds the p99 for the most recent second. This way we can get the worst p99 value we find
static void sample_feedback(void) {
  __u64 seq, p99, slo;
  
  if (read_feedback(feedback_path, &seq, &p99, &slo) < 0)
    //error reading the file
    return;
  //nothing new occurred, we are at the same sequence
  if (seq == last_seq)
    return;
  //increase the p99 if we found worse during this new sample
  //i chose this because it is better to overreact to latency and give to LC, rather than violate the score, so we choose the worst p99 latency found
  last_seq = seq;
  slo_us = slo;
  if (p99 > win_max_p99)
    win_max_p99 = p99;
  //add 1 to the number of samples performed
  win_samples++;
    
}

static int on_cpu_fd;
static int n_online;
static int online[MAX_CPUS];
static int lc_count;
static int test_cpu[MAX_TEST_CPUS];
static int be_floor;

static int read_online_cpus(int *ids, int max) {
  char line[1024];
  FILE *f = fopen("/sys/devices/system/cpu/online", "r");
  int n = 0;
  
  //return an error if we could not open or if the file was empty
  if (!f)
    return -1;
  if (!fgets(line, sizeof(line), f)) {
    fclose(f);
    return -1;
  }
  fclose(f);
  
  //claude suggested and explained the use of strtok for reading through the lines separated by commas and helped with scanning technicalities
  for (char *tok = strtok(line, ",\n"); tok; tok = strtok(NULL, ",\n")) {
    int a, b;
    //go through the sequential list of available cpus
    if (sscanf(tok, "%d-%d", &a, &b) == 2) {
      for (int c = a; c <= b && n < max; c++) {
        ids[n] = c;
        n++;
      }
    } else if (sscanf(tok, "%d", &a) == 1 && n < max) {//when a single cpu stands alone with no sequence
      ids[n] = a;
      n++;
    }
  }
  return n;
} 

static struct scx_heracles *g_skel;

//class of cpus keps in on_CPU (see bpf code). During dynamic partition, loader updates regularly the class so this is required
static void set_cpu_class(int cpu, __u8 cls) {
  __u32 key = cpu;
  
  if (bpf_map_update_elem(on_cpu_fd, &key, &cls, BPF_ANY))
    fprintf(stderr, "CPU class update failed");
}

//updates info to the side_load file about number of side load CPUs
//use of COW (write first to temp before publishing) to avoid partial update
static void publish_side(int be_cores) {
  char tmp[4096];
  FILE *f;
  
  if (!side_path)
    return;
    
  snprintf(tmp, sizeof(tmp), "%s.tmp", side_path);
  f = fopen(tmp, "w");
  if (!f) {
    return;
  }
  //store number of be cores
  fprintf(f, "%d\n", be_cores);
  fclose(f);
  
  //rename to replace the whole file at once
  rename(tmp, side_path);
  
}

//first k CPUs are set to be used for LC
static void set_lc_count(int k) {
//be_floor is the minimum possible amount of CPUs for BE tasks, so LC tasks must be at most the remaining test cpus - be_floor
    int max_k = n_test - be_floor;
    
    //keep the number of LC cpus bounded
    if (k < MIN_LC_CPUS)
      k = MIN_LC_CPUS;
    if (k > max_k)
      k = max_k;
      
    //test_cpu has the class of each cpu, set the first k as LC, otherwise BE
    for (int i = 0; i < n_test; i++)
      set_cpu_class(test_cpu[i], i<k ? TASK_LC : TASK_BE);
    lc_count = k;
    
    //set nr be cpus, needed for the bpf program
    g_skel->bss->nr_be_cpus = n_test - k;
    //n_test - lc_count gives be cpus. Publish
    publish_side(n_test - lc_count);
    kick_idle();
}

static int init_layout(void) {
  n_online = read_online_cpus(online, MAX_CPUS);
  if (n_online < n_test) {
    printf("Not enough online CPUs\n");
    return -1;
  }
  
  for (int i = 0; i<n_test;i++) 
    test_cpu[i] = online[i];
  for (int i = n_test; i<n_online;i++)
    //other cpus run other tasks
    set_cpu_class(online[i], TASK_OTHER);
  //given by "l" options, sets up the lc tasks at init
  set_lc_count(nr_lc_init);
  return 0;
}

static bool be_on = true;
static double cooldown_until;

// number of LC CPUs needed so that per-LC-core utilization is <= util.
// load is a fraction of peak QPS for all n_test CPUs, so load * n_test is
// the number of CPU-equivalents the workload needs.
static int lc_needed(double load, double util) {
  //divide by util (0.80) so that load does not exceed 80%. 0.999 for ceil 
  int need = (int)(load * n_test / util + 0.999);
  int max_k = n_test - be_floor;

  if (need < MIN_LC_CPUS)
    need = MIN_LC_CPUS;
  if (need > max_k)
    need = max_k;
  return need;
}

// all be cpus become lc
static void disable_be(void) {
  set_lc_count(n_test);
  be_on = false;
}

// re-enable BE with one spare LC CPU above what the load needs, instead of
// starting from the floor and regrowing one CPU per interval
static void enable_be(double load) {
  int k = lc_needed(load, lc_target_util) + 1;

  if (k > n_test - MIN_BE_CPUS)
    k = n_test - MIN_BE_CPUS;
  set_lc_count(k);
  be_on = true;
}

static void controller_step(double load, double slack, double now) {
  int need = lc_needed(load, lc_target_util);

  // cooldown: BE stays off, nothing to do (LC already has every CPU)
  if (now < cooldown_until)
    return;
  //modify lc_borrow. When slack is high enough, we allow be cpus to borrow lc cpus rather than letting them idle
  u32 borrow = (be_on && slack >= SLACK_SHRINK);
  bool turning_on = borrow && !g_skel->bss->lc_borrow;
  //found no significant improvement in latency or throughput when performing this, but kept to show the concept. Suffices to remove this line and set lc_borrow to 0 to disable borrowing
  g_skel->bss->lc_borrow = borrow;
  //if we just changed to allow borrow, this also needs kicking the enqueued BE tasks
  if (turning_on)
    kick_idle();
    
  // hard violation: disable BE and back off
  if (slack < 0) {
    disable_be();
    cooldown_until = now + cooldown_sec;
    return;
  }

  // very high load: BE gets nothing
  if (load > LOAD_HI) {
    if (be_on)
      disable_be();
    return;
  }

  // BE currently off: bring it back once load and slack are both comfortable
  if (!be_on) {
    if (load < LOAD_LO && slack >= SLACK_GROW)
      enable_be(load);
    return;
  }

  //load says LC needs more CPUs than it has. Act now, don't wait
  // for p99 to blow up (slack is a lagging signal, load is the leading one)
  if (lc_count < need) {
    set_lc_count(need);
    return;
  }

  //slack very low even though load looks fine (interference, bursts)
  if (slack < SLACK_SHRINK) {
    set_lc_count(n_test - MIN_BE_CPUS);
    return;
  }

  // slack in [SLACK_SHRINK, SLACK_GROW): hold
  if (slack < SLACK_GROW)
    return;

  // plenty of slack: go straight to the load-derived size plus a spare,
  // instead of -1 per interval. The spare acts as the hysteresis band.
  int want = need + LC_SPARE;
  if (lc_count > want)
    set_lc_count(want);
}

static __u64 run(void) {
  int nr_cpus = libbpf_num_possible_cpus();
  struct scx_heracles *skel = SCX_OPS_OPEN(heracles_ops, scx_heracles);
  struct bpf_link *link;
  __u64 ecode;
  
  skel->rodata->be_cgrp_id = cgroup_id(be_path);
  skel->rodata->lc_cgrp_id = cgroup_id(lc_path);
  skel->rodata->nr_lc_cpus = nr_lc_init;

  SCX_OPS_LOAD(skel, heracles_ops, scx_heracles, uei);
  link = SCX_OPS_ATTACH(skel, heracles_ops, scx_heracles);

    //skel contains the info on all the maps defined in bpf
  //bpf_map__fd produces the file descriptor of the given file
  //see usage in read_stats above
 // int hist_fd = bpf_map__fd(skel->maps.latency_hist);
  
  //get the cpu class map from the bpf 
  on_cpu_fd = bpf_map__fd(skel->maps.on_CPU);
  
  last_seq = 0;
  win_max_p99 = 0;
  slo_us = 0;
  win_samples = 0;
  be_on = true;
  cooldown_until = 0;
  __u64 ops_prev = 0;
  bool have_ops = false;
  double t_ops_prev = 0;
  double t_last = now_sec();
  
  g_skel = skel;
  
  //out with exit if the layout did not work
  if (init_layout() < 0)
    exit_req = 1;
  
  //start enabled as slack is hgih when nothing runs. Set to 0 to disable borrowing
  skel->bss->lc_borrow = 1;
  
  //before OPEN and after LOAD
  //sets the path to recognize a be task as such, loads in the path and the nr of lc_cpus for the bpf program to use
  
  //dynamic allocation required as latency is polled over runtime
  __u64 *values = calloc(nr_cpus, sizeof(__u64));
  
  //will contain the previous histogram values
 // static __u64 previous[NR_BUCKETS] = {0};
  
  //this is our infinite loop, notice we sleep n seconds (time set to 1 but this is yet to be decided as well) and after some time we poll for latency
  while (!exit_req && !UEI_EXITED(skel, uei)) { 
    usleep(SAMPLE_USEC);
    //get p99 latency
    sample_feedback();
    
    double now = now_sec();
    //skip the controller change if we haven't reached the polling time (15 sec)
    if (now - t_last < ctrl_sec)
      continue;
    t_last = now;
    
   // __u64 change[NR_BUCKETS] = {0};
    
   /* for (__u32 bucket = 0; bucket < NR_BUCKETS ; bucket++) {
    
      //place the percpu array contained in bucket, in the dynamically allocated array values
      if (bpf_map_lookup_elem(hist_fd, &bucket, values) != 0) {
        //skip the bucket if there was an error reading it
        continue;
      }
      __u64 current = 0;
      
      //only for diagnostic purposes, originally used to actually poll latency
      //here the cpus that are in the histogram are only the ones that are running lc processes. This is garanteed because inside the bpf program we only record latency in the histogram when task_is_be is false.
      //this follows the polling of tail lc latency as was done in heracles
      //we can't simply poll for cpus denoted as LC because we sometimes give exceptions to be tasks, place in LC cpus if we cannot find a BE cpu in their affinity.
      for (int c = 0; c < nr_cpus ; c++)
        //sum all of the latencies
        current += values[c];
        
      //find the difference in latency between the current histogram and previous, bucket by bucket
      //the difference in the histogram corresponding to the 1 second sleep time
      change[bucket] = current - previous[bucket];
      previous[bucket] = current;
    }
    
    __u64 sched_p95_ns = tail_latency(change);
    */
    double load = -1;
    __u64 ops_now;
    double t_ops = now_sec();
    if (memcached_ops(&ops_now) == 0) {
      if (have_ops && ops_now >= ops_prev && t_ops > t_ops_prev){
        //compare current qps with the peak qps to get the load (at what percentage of requests to the memcached have we reached)
        load = (double)(ops_now - ops_prev) / (t_ops - t_ops_prev) / peak_qps;
        }
      ops_prev = ops_now;
        
      t_ops_prev = t_ops;
      have_ops = true;
    }
    
    //compute the slack
    bool have_slack = win_samples > 0 && slo_us > 0;
    double slack = 0;
    __u64 p99_us = win_max_p99;
    
    if (have_slack)
      slack = ((double)slo_us - (double)p99_us) / (double)slo_us;
      
    win_max_p99 = 0;
    win_samples = 0;
      
    //only take the controller step if we computed a new load and slack
    if (load >= 0 && have_slack)
      controller_step(load,slack,now);
    
    __u64 stats[4];

    read_stats(skel, stats);
    printf("lc_dsq=%llu be_dsq=%llu other_dsq=%llu local=%llu\n", stats[0], stats[1], stats[2], stats[3]);
    printf("ctl: load=%.3f p99_us=%llu slo_us=%llu slack=%.3f lc_cpus=%d "
           "be_cpus=%d be_on=%d\n",
           load, (unsigned long long)p99_us, (unsigned long long)slo_us, slack,
           lc_count, n_test - lc_count, be_on);
    fflush(stdout);
  }
  
  //free any dynamic allocation
  free(values);

  bpf_link__destroy(link);
  ecode = UEI_REPORT(skel, uei);
  scx_heracles__destroy(skel);
  
  return ecode;

}


int main(int argc, char **argv) {
  __s32 opt;
  __u64 ecode;

  libbpf_set_print(libbpf_print_fn);
  signal(SIGINT, sigint_handler);
  signal(SIGTERM, sigint_handler);

  while ((opt = getopt(argc, argv, "vhL:f:b:l:c:p:m:s:i:C:w:")) != -1) {
    switch (opt) {
      case 'b':
        be_path = optarg;
        break;
      case 'l':
        nr_lc_init = atoi(optarg);
        break;
      case 'c':
        n_test = atoi(optarg);
        break;
      case 'p':
        peak_qps = atof(optarg);
        break;
      case 'm':
        mc_port = atoi(optarg);
        break;
      case 'f':
        feedback_path = optarg;
        break;
      case 's':
        side_path = optarg;
        break;
      case 'i':
        ctrl_sec = atoi(optarg);
        break;
      case 'C':
        cooldown_sec = atoi(optarg);
        break;
      case 'v':
        verbose = true;
        break;
      case 'L':
        lc_path = optarg;
        break;
      default:
        fprintf(stderr, help_fmt, basename(argv[0]));
        return opt != 'h';
    }
  }
  
  be_floor = side_path ? 0 : 1;
  
  //bounds checks
if (n_test < MIN_LC_CPUS + be_floor || n_test > MAX_TEST_CPUS || peak_qps <= 0 ||
    !feedback_path || ctrl_sec < 1) {
  fprintf(stderr, "need -c (>=%d..%d), -p > 0, -f <feedback>, and -i >= 1\n",
          MIN_LC_CPUS + be_floor, MAX_TEST_CPUS);
    return 1;
  }
  if (nr_lc_init < 0)
  //default value is half of cpus
    nr_lc_init = n_test / 2;
  if (nr_lc_init < MIN_LC_CPUS || nr_lc_init >= n_test) {
    fprintf(stderr, "-l must be in [%d, %d)\n", MIN_LC_CPUS, n_test);
    return 1;
  }

  //run unless an error code or exit request
  do {
    ecode = run();
  } while (!exit_req && UEI_ECODE_RESTART(ecode));
  return 0;
}
