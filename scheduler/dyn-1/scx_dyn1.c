/* SPDX-License-Identifier: GPL-2.0 */
/* Userspace loader for the dyn-1 two-class scheduler. */
#include <assert.h>
#include <libgen.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <bpf/bpf.h>
#include <scx/common.h>

#include "scx_dyn1.bpf.skel.h"

#define MAX_CPUS 64
#define CLASS_NR 3
#define STAT_NR 6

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
    "Memcached keeps at least -F cores (a quarter of -c when -F is omitted),\n"
    "and at least half once p99 is at or above half the SLO. -M replaces both\n"
    "with a list of p99 levels.\n"
    "\n"
    "Usage: %s [-nv] [-c N] [-F N] [-M LIST] [-P 0|1] [-C MS] [-A PCT] [-D PCT] "
    "[-S US] [-R US] [-b 0|1] [-B MS] [-f FILE] [-s FILE]\n"
    "\n"
    "  -c N          Test set size. Memcached starts at the floor, never "
    "drops\n"
    "                below it, and may grow to N. Without -M it returns to at\n"
    "                least N/2 when p99 is at least half the SLO\n"
    "  -F N          Floor when -M is omitted. At least 1\n"
    "  -M LIST       Minimum cores by p99 (or utilization %% when -P 0), as\n"
    "                above:cores pairs separated by commas. 0:2,500:4 keeps 2\n"
    "                cores, and 4 once p99 is at least 500. Replaces -F and\n"
    "                the half-SLO step\n"
    "  -P 0|1        Sample p99 latency for policy decisions (default 1). When\n"
    "                0, -M thresholds match utilization %%, rise is\n"
    "                disabled, and shedding ignores p99\n"
    "  -C MS         Shedding cooldown in ms (default 3000). Starts when the\n"
    "                idle window first allows a shed\n"
    "  -A PCT        Add-core utilization threshold (default 80, PCT is "
    "1..99).\n"
    "                A full window above it adds one core\n"
    "  -D PCT        Remove-core utilization threshold (default 60, PCT is "
    "1..99).\n"
    "                Shed only when the cores left behind would stay at or\n"
    "                below it, and the cooldown still has to elapse\n"
    "  -S US         Stop shedding when p99 is at or above this. Default is\n"
    "                60%% of the SLO\n"
    "  -R US         Add one core per this much p99 rise. Default is 10%% of\n"
    "                the SLO. A rise of 200 with -R 100 adds 2 cores\n"
    "  -b 0|1        Batch pinned background jobs on side cores (default 1)\n"
    "  -B MS         Background-job batch cooldown in ms (default 200)\n"
    "  -f FILE       Read \"seq p99_us slo_us\" and step the Memcached core "
    "count\n"
    "  -s FILE       Write the cores left for the side load when that count\n"
    "                changes\n"
    "  -n            Verify BPF programs without attaching the scheduler\n"
    "  -v            Print libbpf debug messages\n"
    "  -h            Display this help and exit\n";

static bool verbose;
static bool verify_only;
static bool p99_sampling_enabled = true;
static const char *feedback_path;
static const char *side_path;
static volatile int exit_requested;

#include "policies/policy.h"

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

/* Tick counters from the previous read of /proc/stat, per CPU. */
static __u64 stat_idle[MAX_CPUS];
static __u64 stat_total[MAX_CPUS];
static bool stat_valid[MAX_CPUS];
static __u32 stat_epoch;

/* Online CPU ids, in the order placement.h hands them to memcached. */
static __u32 online_ids(__u32 *out, __u32 cap) {
  FILE *file = fopen("/sys/devices/system/cpu/online", "r");
  __u32 count = 0, start, end;
  int separator;

  if (!file)
    return 0;
  while (count < cap && fscanf(file, "%u", &start) == 1) {
    separator = fgetc(file);
    end = start;
    if (separator == '-') {
      if (fscanf(file, "%u", &end) != 1 || end < start)
        break;
      separator = fgetc(file);
    }
    for (; start <= end && count < cap; ++start)
      out[count++] = start;
    if (separator != ',')
      break;
  }
  fclose(file);
  return count;
}

/* Idle over the memcached cores since the previous call. The first call only
 * records a baseline. A core-set change drops baselines so a core that just
 * joined does not contribute the time it spent elsewhere. */
static void sample_idle(void) {
  __u32 online[MAX_CPUS];
  __u32 count, index, limit;
  bool chosen[MAX_CPUS] = {0};
  FILE *file;
  char line[256];
  __u64 idle_sum = 0, total_sum = 0;
  bool any = false;

  if (stat_epoch != idle_epoch) {
    memset(stat_valid, 0, sizeof(stat_valid));
    stat_epoch = idle_epoch;
  }
  count = online_ids(online, MAX_CPUS);
  limit = slo_limit < count ? slo_limit : count;
  for (index = 0; index < limit; ++index) {
    if (online[index] < MAX_CPUS)
      chosen[online[index]] = true;
  }
  for (index = 0; index < MAX_CPUS; ++index) {
    if (!chosen[index])
      stat_valid[index] = false;
  }

  file = fopen("/proc/stat", "r");
  if (!file)
    return;
  while (fgets(line, sizeof(line), file)) {
    unsigned cpu;
    unsigned long long user, nice, system, idle, iowait, irq, soft, steal;
    __u64 total, idle_ticks, delta;

    /* %u skips spaces, so the aggregate "cpu  ..." line would be read as
     * cpu 0 and wipe that core's baseline. A per-CPU line has a digit. */
    if (line[0] != 'c' || line[1] != 'p' || line[2] != 'u' || line[3] < '0' ||
        line[3] > '9')
      continue;
    if (sscanf(line, "cpu%u %llu %llu %llu %llu %llu %llu %llu %llu", &cpu,
               &user, &nice, &system, &idle, &iowait, &irq, &soft, &steal) != 9)
      continue;
    if (cpu >= MAX_CPUS || !chosen[cpu])
      continue;
    total = user + nice + system + idle + iowait + irq + soft + steal;
    idle_ticks = idle;
    if (stat_valid[cpu] && total >= stat_total[cpu] &&
        idle_ticks >= stat_idle[cpu]) {
      delta = total - stat_total[cpu];
      if (delta > 0) {
        idle_sum += idle_ticks - stat_idle[cpu];
        total_sum += delta;
        any = true;
      }
    }
    stat_total[cpu] = total;
    stat_idle[cpu] = idle_ticks;
    stat_valid[cpu] = true;
  }
  fclose(file);
  if (any)
    idle_note(idle_sum, total_sum);
}

/* Called every 10 ms. */
static void read_feedback(struct scx_dyn1 *skel) {
  sample_idle();
  FILE *file;
  __u32 seq, p99_us, slo_us, previous;

  if (!p99_sampling_enabled) {
    previous = slo_limit;
    policy_on_feedback(0, 0, 0);
    if (previous != slo_limit)
      publish_side();
    write_limit(skel);
    return;
  }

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

  previous = slo_limit;
  policy_on_feedback(seq, p99_us, slo_us);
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
         "enq_slo=%llu enq_side=%llu enq_other=%llu local=%llu "
         "batch_switches=%llu batch_jobs=%llu dt_ms=10 idle_pct=%u\n",
         runnable[1], runnable[2], runnable[0], len ? slo : "-", slo_limit,
         feedback_p99_us, feedback_slo_us, totals[1], totals[2], totals[0],
         totals[3], totals[4], totals[5], idle_percent());
  fflush(stdout);
}

/* "0:2,500:4" — p99 at or above the first number keeps at least that many
 * cores. */
static void minimum_parse(const char *spec) {
  const char *cursor = spec;

  if (!cursor)
    return;
  while (*cursor) {
    char *end;
    long above, cores;

    while (*cursor == ',')
      cursor++;
    if (!*cursor)
      break;
    above = strtol(cursor, &end, 10);
    if (end == cursor || *end != ':')
      break;
    cursor = end + 1;
    cores = strtol(cursor, &end, 10);
    if (end == cursor)
      break;
    if (above < 0)
      above = 0;
    if (cores < 0)
      cores = 0;
    minimum_add((__u32)above, (__u32)cores);
    cursor = end;
  }
}

int main(int argc, char **argv) {
  struct scx_dyn1 *skel;
  struct bpf_link *link = NULL;
  __u64 exit_code;
  int option;
  __u32 floor_cores = 0;
  bool floor_set = false;
  __u32 batch_ms = 200;
  __u32 batch_enabled = 1;
  __u32 shed_cooldown_ms = 3000;
  __u32 shed_stop_above_us = 0;
  bool shed_stop_set = false;
  __u32 rise_every_us = 0;
  bool rise_set = false;
  __u32 util_add_over_pct = 80;
  __u32 util_remove_below_pct = 60;

  libbpf_set_print(libbpf_print_fn);
  signal(SIGINT, signal_handler);
  signal(SIGTERM, signal_handler);

  optind = 1;
  slo_cap = count_online();
  skel = open_scheduler();
  while ((option = getopt(argc, argv, "nvhP:C:A:D:S:R:M:b:B:F:f:c:s:")) != -1) {
    __u32 managed;

    switch (option) {
    case 'P':
      p99_sampling_enabled = atoi(optarg) != 0;
      break;
    case 'c':
      managed = atoi(optarg);
      if (managed > 0 && (slo_cap == 0 || managed < slo_cap))
        slo_cap = managed;
      break;
    case 'F':
      floor_set = true;
      floor_cores = atoi(optarg);
      break;
    case 'M':
      minimum_parse(optarg);
      break;
    case 'b':
      batch_enabled = atoi(optarg) ? 1 : 0;
      break;
    case 'B':
      batch_ms = atoi(optarg);
      break;
    case 'C':
      shed_cooldown_ms = atoi(optarg);
      break;
    case 'A':
      util_add_over_pct = atoi(optarg);
      break;
    case 'D':
      util_remove_below_pct = atoi(optarg);
      break;
    case 'S':
      shed_stop_set = true;
      shed_stop_above_us = atoi(optarg);
      break;
    case 'R':
      rise_set = true;
      rise_every_us = atoi(optarg);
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

  policy_init(p99_sampling_enabled, floor_set, floor_cores, shed_cooldown_ms,
              shed_stop_set, shed_stop_above_us, util_add_over_pct,
              util_remove_below_pct, rise_set, rise_every_us);
  skel->rodata->batch_on = batch_enabled;
  skel->rodata->batch_ns = (__u64)batch_ms * 1000000ULL;
  skel->rodata->slo_floor = slo_floor;
  SCX_OPS_LOAD(skel, dyn_ops, scx_dyn1, uei);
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
    usleep(10 * 1000);
  }

  bpf_link__destroy(link);
  report(skel);
  exit_code = UEI_REPORT(skel, uei);
  scx_dyn1__destroy(skel);
  return exit_code ? 1 : 0;
}
