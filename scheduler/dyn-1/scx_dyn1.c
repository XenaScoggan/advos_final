/* SPDX-License-Identifier: GPL-2.0 */
/* Userspace loader for the dyn-1 two-class scheduler. */
#include <assert.h>
#include <libgen.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <bpf/bpf.h>
#include <scx/common.h>

#include "scx_dyn1.bpf.skel.h"

#define MAX_CPUS 64
#define CLASS_NR 3
#define STAT_NR 4

static const char help_fmt[] =
    "Bare-bones SLO / side-load scheduler.\n"
    "\n"
    "Memcached (comm memcached or mc-*) and GAPBS (comm pr, pr_spmv, bc, bfs, "
    "cc,\n"
    "cc_sv, sssp, tc) or stress-ng (comm stress-ng, stress-ng-matri,\n"
    "stress-ng-prime) are kept on separate cores. The first N online CPUs are\n"
    "given to memcached. N starts at a quarter of the test set so the side "
    "load\n"
    "has cores before the first p99 sample. Offline SMT siblings are skipped.\n"
    "Memcached keeps at least a quarter of -c, and at least half once p99 is\n"
    "at or above half the SLO.\n"
    "\n"
    "Usage: %s [-nv] [-c N] [-f FILE] [-s FILE]\n"
    "\n"
    "  -c N          Test set size. Memcached starts at N/4, never drops "
    "below\n"
    "                it, returns to at least N/2 when p99 is at least half "
    "the\n"
    "                SLO, and may grow to N\n"
    "  -f FILE       Read \"seq p99_us slo_us\" and step the Memcached core "
    "count\n"
    "  -s FILE       Write the cores left for the side load when that count\n"
    "                changes\n"
    "  -n            Verify BPF programs without attaching the scheduler\n"
    "  -v            Print libbpf debug messages\n"
    "  -h            Display this help and exit\n";

static bool verbose;
static bool verify_only;
static const char *feedback_path;
static const char *side_path;
static __u32 feedback_seq;
static __u32 feedback_p99_us;
static __u32 feedback_slo_us;
/* One-second p99 samples, oldest first. A rise across this window adds a core.
 */
static __u32 p99_window[3];
static __u32 p99_window_len;
static __u32 slo_limit;
static __u32 slo_cap;
static __u32 slo_floor;
/* p99 at or above half the SLO jumps the limit up to here. */
static __u32 slo_half;
/* Monotonic ms of the last core change that starts the shed cooldown. */
static __u64 last_shed_ms;
static volatile int exit_requested;

static __u32 count_online(void) {
  FILE *file = fopen("/sys/devices/system/cpu/online", "r");
  __u32 count = 0, start, end;
  int separator;

  if (!file)
    return MAX_CPUS;
  while (fscanf(file, "%u", &start) == 1) {
    separator = fgetc(file);
    if (separator == '-') {
      if (fscanf(file, "%u", &end) != 1 || end < start)
        break;
      count += end - start + 1;
      separator = fgetc(file);
    } else {
      count++;
    }
    if (separator != ',')
      break;
  }
  fclose(file);
  return count ? count : 1;
}

static int libbpf_print_fn(enum libbpf_print_level level, const char *format,
                           va_list args) {
  if (level == LIBBPF_DEBUG && !verbose)
    return 0;
  return vfprintf(stderr, format, args);
}

static void signal_handler(int signo) {
  (void)signo;
  exit_requested = 1;
}

static void read_stats(struct scx_dyn1 *skel, __u64 *totals) {
  int nr_cpus = libbpf_num_possible_cpus();
  __u64 per_cpu[STAT_NR][nr_cpus];
  __u32 index;

  assert(nr_cpus > 0);
  memset(totals, 0, sizeof(totals[0]) * STAT_NR);
  for (index = 0; index < STAT_NR; ++index) {
    int cpu;

    if (bpf_map_lookup_elem(bpf_map__fd(skel->maps.stats), &index,
                            per_cpu[index]) < 0)
      continue;
    for (cpu = 0; cpu < nr_cpus; ++cpu)
      totals[index] += per_cpu[index][cpu];
  }
}

// opens the BPF skeleton without loading it yet
static struct scx_dyn1 *open_scheduler(void) {
  struct scx_dyn1 *skel = scx_dyn1__open();

  SCX_BUG_ON(!skel, "Could not open scx_dyn1");
  skel->struct_ops.dyn_ops->hotplug_seq = scx_hotplug_seq();
  SCX_ENUM_INIT(skel);
  return skel;
}

// writes slo_limit into key 0 of the slo_limit
static void write_limit(struct scx_dyn1 *skel) {
  __u32 key = 0;

  bpf_map_update_elem(bpf_map__fd(skel->maps.slo_limit), &key, &slo_limit,
                      BPF_ANY);
}

static void write_floor(struct scx_dyn1 *skel) {
  __u32 key = 0;

  bpf_map_update_elem(bpf_map__fd(skel->maps.slo_floor), &key, &slo_floor,
                      BPF_ANY);
}

/* Cores not given to memcached. The runner stops the spare GAPBS processes. */
static void publish_side(void) {
  char temporary[4096];
  FILE *file;
  __u32 side;
  int wrote;

  if (!side_path)
    return;
  side = slo_limit >= slo_cap ? 0 : slo_cap - slo_limit;
  wrote = snprintf(temporary, sizeof(temporary), "%s.tmp", side_path);
  if (wrote < 0 || wrote >= (int)sizeof(temporary))
    return;
  file = fopen(temporary, "w");
  if (!file)
    return;
  fprintf(file, "%u\n", side);
  if (fclose(file) != 0)
    return;
  rename(temporary, side_path);
}

static __u64 mono_ms(void) {
  struct timespec now;

  clock_gettime(CLOCK_MONOTONIC, &now);
  return (__u64)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Called every 100 ms. A new memtier line refreshes p99 and can add several
 * cores for a fast rise. Until the next line, the same p99 keeps stepping one
 * core per call. Giving a core to the side load waits out the cooldown, and
 * taking a core back restarts that wait. */
static void read_feedback(struct scx_dyn1 *skel) {
  FILE *file;
  __u32 seq, p99_us, slo_us, ago, step, add, previous;

  if (!feedback_path)
    return;
  file = fopen(feedback_path, "r");
  if (!file)
    return;
  if (fscanf(file, "%u %u %u", &seq, &p99_us, &slo_us) != 3) {
    fclose(file);
    return;
  }
  fclose(file);
  if (seq == 0 || slo_us == 0)
    return;

  add = 0;
  previous = slo_limit;
  if (seq != feedback_seq) {
    feedback_seq = seq;
    feedback_p99_us = p99_us;
    feedback_slo_us = slo_us;

    /* Each 10% of the SLO in the 3-second rise is one more Memcached core. */
    ago = p99_window_len == 3 ? p99_window[0] : 0;
    if (ago != 0 && p99_us > ago) {
      step = slo_us / 10;
      if (step == 0)
        step = 1;
      add = (p99_us - ago) / step;
    }
    if (p99_window_len < 3) {
      p99_window[p99_window_len++] = p99_us;
    } else {
      p99_window[0] = p99_window[1];
      p99_window[1] = p99_window[2];
      p99_window[2] = p99_us;
    }
  }

  if (add == 0 && feedback_p99_us >= feedback_slo_us - feedback_slo_us / 5)
    add = 1;
  /* One step, not one core per tick. Below this, shedding may continue. */
  if (feedback_p99_us >= feedback_slo_us / 2 && slo_limit < slo_half)
    slo_limit = slo_half;
  if (add > 0) {
    if (slo_limit < slo_cap) {
      __u32 room = slo_cap - slo_limit;

      if (add > room)
        add = room;
      slo_limit += add;
    }
  } else if (feedback_p99_us < feedback_slo_us - (feedback_slo_us * 2) / 5 &&
             slo_limit > slo_floor) {
    /* At or above half the SLO, do not shed through the half-core line. */
    __u32 low = feedback_p99_us >= feedback_slo_us / 2 ? slo_half : slo_floor;

    if (slo_limit > low) {
      __u64 now = mono_ms();

      if (last_shed_ms == 0 || now - last_shed_ms >= 5000) {
        slo_limit--;
        last_shed_ms = now;
      }
    }
  }
  if (slo_limit > previous)
    last_shed_ms = mono_ms();
  if (previous != slo_limit)
    publish_side();
  write_limit(skel);
}

static void report(struct scx_dyn1 *skel) {
  __u32 runnable[CLASS_NR] = {0};
  __u32 class, cpu;
  __u64 totals[STAT_NR];
  char slo[MAX_CPUS * 4] = {0};
  int len = 0;

  for (class = 0; class < CLASS_NR; ++class)
    bpf_map_lookup_elem(bpf_map__fd(skel->maps.runnable), &class,
                        &runnable[class]);
  read_stats(skel, totals);
  for (cpu = 0; cpu < MAX_CPUS; ++cpu) {
    __u32 owner = 0;

    if (bpf_map_lookup_elem(bpf_map__fd(skel->maps.cpu_class), &cpu, &owner) <
        0)
      break;
    if (owner == 1 && len < (int)sizeof(slo) - 4)
      len +=
          snprintf(slo + len, sizeof(slo) - len, "%s%u", len ? "," : "", cpu);
  }
  printf("slo_runnable=%u side_runnable=%u other_runnable=%u "
         "slo_cpus=%s slo_limit=%u p99_us=%u slo_us=%u "
         "enq_slo=%llu enq_side=%llu enq_other=%llu local=%llu dt_ms=100\n",
         runnable[1], runnable[2], runnable[0], len ? slo : "-", slo_limit,
         feedback_p99_us, feedback_slo_us, totals[1], totals[2], totals[0],
         totals[3]);
  fflush(stdout);
}

int main(int argc, char **argv) {
  struct scx_dyn1 *skel;
  struct bpf_link *link = NULL;
  __u64 exit_code;
  int option;

  libbpf_set_print(libbpf_print_fn);
  signal(SIGINT, signal_handler);
  signal(SIGTERM, signal_handler);

  optind = 1;
  slo_cap = count_online();
  skel = open_scheduler();
  while ((option = getopt(argc, argv, "nvhf:c:s:")) != -1) {
    __u32 managed;

    switch (option) {
    case 'c':
      managed = atoi(optarg);
      if (managed > 0 && (slo_cap == 0 || managed < slo_cap))
        slo_cap = managed;
      break;
    case 'f':
      feedback_path = optarg;
      break;
    case 's':
      side_path = optarg;
      break;
    case 'n':
      verify_only = true;
      break;
    case 'v':
      verbose = true;
      break;
    default:
      fprintf(stderr, help_fmt, basename(argv[0]));
      return option != 'h';
    }
  }

  SCX_OPS_LOAD(skel, dyn_ops, scx_dyn1, uei);
  /* Quarter is the floor. Half is the immediate step when p99 reaches half
   * the SLO. A limit of zero means every online CPU, so a tiny set stays at
   * one. */
  slo_floor = slo_cap / 4;
  if (slo_floor < 1)
    slo_floor = 1;
  slo_half = slo_cap / 2;
  if (slo_half < slo_floor)
    slo_half = slo_floor;
  slo_limit = slo_floor;
  write_floor(skel);
  write_limit(skel);
  publish_side();
  if (verify_only) {
    printf("BPF scheduler programs verified without attachment\n");
    scx_dyn1__destroy(skel);
    return 0;
  }
  link = SCX_OPS_ATTACH(skel, dyn_ops, scx_dyn1);

  while (!exit_requested && !UEI_EXITED(skel, uei)) {
    read_feedback(skel);
    report(skel);
    usleep(100 * 1000);
  }

  bpf_link__destroy(link);
  report(skel);
  exit_code = UEI_REPORT(skel, uei);
  scx_dyn1__destroy(skel);
  return exit_code ? 1 : 0;
}
