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
#include "scx_custom_static.bpf.skel.h"
#include<sys/stat.h>

const char help_fmt[] =
    "A static partition sched_ext scheduler.\n"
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

static void read_stats(struct scx_custom_static *skel, __u64 *stats) {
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

int main(int argc, char **argv) {
  struct scx_custom_static *skel;
  struct bpf_link *link;
  __s32 opt;
  __u64 ecode;
  
  //we start with a basic value of 2, this may change later, especially in the dynamic case
  __u32 nr_lc_cpus = libbpf_num_possible_cpus() / 2;
  const char *be_path = "/sys/fs/cgroup/be";

  libbpf_set_print(libbpf_print_fn);
  signal(SIGINT, sigint_handler);
  signal(SIGTERM, sigint_handler);
restart:
  optind = 1;
  skel = SCX_OPS_OPEN(custom_static_ops, scx_custom_static);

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
  skel->rodata->be_cgrp_id = cgroup_id(be_path);
  skel->rodata->nr_lc_cpus = nr_lc_cpus;

  SCX_OPS_LOAD(skel, custom_static_ops, scx_custom_static, uei);
  link = SCX_OPS_ATTACH(skel, custom_static_ops, scx_custom_static);

  while (!exit_req && !UEI_EXITED(skel, uei)) {
    __u64 stats[3];

    read_stats(skel, stats);
    printf("local=%llu lc_dsq=%llu be_dsq=%llu\n", stats[0], stats[1], stats[2]);
    fflush(stdout);
    sleep(1);
  }

  bpf_link__destroy(link);
  ecode = UEI_REPORT(skel, uei);
  scx_custom_static__destroy(skel);

  if (!exit_req && UEI_ECODE_RESTART(ecode))
    goto restart;
  return 0;
}
