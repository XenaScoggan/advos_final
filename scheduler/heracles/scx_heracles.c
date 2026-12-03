/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2022 Meta Platforms, Inc. and affiliates.
 * Copyright (c) 2022 Tejun Heo <tj@kernel.org>
 * Copyright (c) 2022 David Vernet <dvernet@meta.com>
 */
#include <assert.h>
#include <bpf/bpf.h>
#include <libgen.h>
#include <scx/common.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>
#include "scx_heracles.bpf.skel.h"
#include <sys/stat.h>

#define NR_BUCKETS 32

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

static int libbpf_print_fn(enum libbpf_print_level level, const char *format,
                           va_list args) {
  if (level == LIBBPF_DEBUG && !verbose)
    return 0;
  return vfprintf(stderr, format, args);
}

static void sigint_handler(int custom) { exit_req = 1; }

static void read_stats(struct scx_heracles *skel, __u64 *stats) {
  int nr_cpus = libbpf_num_possible_cpus();
  assert(nr_cpus > 0);
  __u64 cnts[3][nr_cpus];
  __u32 idx;

  memset(stats, 0, sizeof(stats[0]) * 3);

  for (idx = 0; idx < 3; idx++) {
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

static __u64 tail_latency(__u64 hist[NR_BUCKETS]) {
  __u64 total = 0;
  
  for (int i = 0; i < NR_BUCKETS; i++)
    //hist[i] is some of latencies that are in ith bucket, for all the cpus
    total += hist[i];
    
  if (total == 0)
    return 0;
  
  //the number which represents 95% of the total tasks being measured 
  __u64 target = (__u64)(0.95 * total);
  
  //we now count the tasks in each bucket until reaching this target value:
  __u64 cumulative = 0;
  
  for (int i = 0; i < NR_BUCKETS; i++) {
    cumulative += hist[i];
    
    if (cumulative >= target) {
      //bitwise shift to the size of the interval (each interval is [2^i, 2^{i + 1}] so shift the bits by i + 1 to get the end of the interval, where 95% of buckets are below.
      return 1ULL << (i + 1);
    }
  }
  return 0;
}

int main(int argc, char **argv) {
  struct scx_heracles *skel;
  struct bpf_link *link;
  __s32 opt;
  __u64 ecode;
  int nr_cpus = libbpf_num_possible_cpus();
  
  //we start with a basic value of 2, this may change later, especially in the dynamic case
  __u32 nr_lc_cpus = libbpf_num_possible_cpus() / 2;
  const char *be_path = "/sys/fs/cgroup/be";

  libbpf_set_print(libbpf_print_fn);
  signal(SIGINT, sigint_handler);
  signal(SIGTERM, sigint_handler);
restart:
  optind = 1;
  skel = SCX_OPS_OPEN(heracles_ops, scx_heracles);
  
  //skel contains the info on all the maps defined in bpf
  //bpf_map__fd produces the file descriptor of the given file
  //see usage in read_stats above
  int hist_fd = bpf_map__fd(skel->maps.latency_hist);

  while ((opt = getopt(argc, argv, "fvhb:l:")) != -1) {
    switch (opt) {
    case 'f':
      skel->rodata->fifo_sched = true;
      break;
    case 'b':
      be_path = optarg;
      break;
    case 'l':
      nr_lc_cpus = atoi(optarg);
      break;
    case 'v':
      verbose = true;
      break;
    default:
      fprintf(stderr, help_fmt, basename(argv[0]));
      return opt != 'h';
    }
  }
  
  
  //between OPEN and after LOAD
  //sets the path to recognize a be task as such, loads in the path and the nr of lc_cpus for the bpf program to use
  
  //dynamic allocation required as latency is polled over runtime
  __u64 *values = calloc(nr_cpus, sizeof(__u64));
  
  //will contain the previous histogram values
  static __u64 previous[NR_BUCKETS];
  
  skel->rodata->be_cgrp_id = cgroup_id(be_path);
  skel->rodata->nr_lc_cpus = nr_lc_cpus;

  SCX_OPS_LOAD(skel, heracles_ops, scx_heracles, uei);
  link = SCX_OPS_ATTACH(skel, heracles_ops, scx_heracles);

  //this is our infinite loop, notice we sleep n seconds (time set to 1 but this is yet to be decided as well) and after some time we poll for latency
  while (!exit_req && !UEI_EXITED(skel, uei)) { 
    __u64 change[NR_BUCKETS] = {0};
    
    for (__u32 bucket = 0; bucket < NR_BUCKETS ; bucket++) {
    
      //place the percpu array contained in bucket, in the dynamically allocated array values
      if (bpf_map_lookup_elem(hist_fd, &bucket, values) != 0) {
        //skip the bucket if there was an error reading it
        continue;
      }
      __u64 current = 0;
      //here the cpus that are in the histogram are only the ones that are running lc processes. This is garanteed because inside the bpf program we only record latency in the histogram when task_is_be is false.
      //this follows the polling of tail lc latency as was done in heracles
      //we can't simply poll for cpus denoted as LC because we sometimes give exceptions to be tasks, place in LC cpus if we cannot find a BE cpu in their affinity.
      for (int cpu = 0; cpu < nr_cpus ; cpu++)
        //sum all of the latencies
        current += values[cpu];
        
      //find the difference in latency between the current histogram and previous, bucket by bucket
      //the difference in the histogram corresponding to the 1 second sleep time
      change[bucket] = current - previous[bucket];
      previous[bucket] = current;
    }
    
    //get LC latency
    __u64 latency = tail_latency(change);
    
    __u64 stats[3];

    read_stats(skel, stats);
    printf("local=%llu lc_dsq=%llu be_dsq=%llu\n", stats[0], stats[1], stats[2]);
    fflush(stdout);
    sleep(1);
  }
  
  //free any dynamic allocation
  free(values);

  bpf_link__destroy(link);
  ecode = UEI_REPORT(skel, uei);
  scx_heracles__destroy(skel);

  if (!exit_req && UEI_ECODE_RESTART(ecode))
    goto restart;
  return 0;
}
