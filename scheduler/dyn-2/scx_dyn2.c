/* SPDX-License-Identifier: GPL-2.0 */
/**
 * @file scx_dyn2.c
 * @brief Userspace loader for the dyn-2 scheduler.
 *
 * Unlike dyn-1's loader, it decides nothing: the core count is chosen in the kernel every
 * millisecond (controller.h). It sets the BPF tunables from the command line, loads and
 * attaches the scheduler, then every 100 ms:
 * - forwards the latest memtier sample from @c -f to the kernel's safety net (@c slo_guard map);
 * - rewrites the @c -s side-cores file when the kernel changed the core count;
 * - prints one report line (<tt>slo_cpus= slo_limit= ... dt_ms=100</tt>), as plot_cpus.py
 *   expects.
 */
#include <assert.h>
#include <libgen.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <bpf/bpf.h>
#include <scx/common.h>

#include "dyn2_abi.h"
/* The skeleton embeds the BPF globals ctrl and ctrl_cfg, so their types must be known here. */
#include "dyn2_controller.h"
#include "scx_dyn2.bpf.skel.h"

/** @brief Highest number of CPUs handled; must match ::MAX_CPUS in shared.h. */
#define MAX_CPUS 64
/** @brief Number of task classes; must match ::CLASS_NR in shared.h. */
#define CLASS_NR 3
/** @brief Number of stats counters; must match ::STAT_NR in shared.h. */
#define STAT_NR 8

/** @brief Usage text printed for @c -h or an unknown option; @c %s is the program name. */
static const char help_fmt[] =
    "SLO / side-load scheduler with an in-kernel core controller and core lending.\n"
    "\n"
    "Memcached (comm memcached or mc-*) and GAPBS (comm pr, pr_spmv, bc, bfs, cc,\n"
    "cc_sv, sssp, tc) or stress-ng (comm stress-ng, stress-ng-matri,\n"
    "stress-ng-prime) get separate cores. The first N online CPUs are memcached's.\n"
    "The kernel picks N every period from memcached's queueing delay and core\n"
    "utilisation. Idle memcached cores are lent to the side load and taken back\n"
    "when memcached needs them.\n"
    "\n"
    "Usage: %s [-nv] [-c N] [-F N] [-f FILE] [-s FILE] [-w 0|1] [-W US] [-b 0|1]\n"
    "       [-B MS] [-P US] [-D US] [-d US] [-U PCT] [-u PCT] [-K MS]\n"
    "\n"
    "  -c N          Test set size: memcached may grow to N cores\n"
    "  -F N          Fewest memcached cores (default 1)\n"
    "  -f FILE       Read \"seq p99_us slo_us\": p99 at the SLO takes every core,\n"
    "                at 80%% of it blocks giving cores back\n"
    "  -s FILE       Write the cores left for the side load when that count\n"
    "                changes\n"
    "  -w 0|1        Lend idle memcached cores to the side load (default 1)\n"
    "  -W US         Longest a borrower keeps a memcached core (default 200)\n"
    "  -b 0|1        Batch pinned background jobs on side cores (default 1)\n"
    "  -B MS         Background-job batch cooldown in ms (default 200)\n"
    "  -P US         Controller period (default 1000)\n"
    "  -D US         Queueing delay that adds cores (default 50)\n"
    "  -d US         Queueing delay below which cores may be given back (default 10)\n"
    "  -U PCT        Memcached core utilisation that adds a core (default 80)\n"
    "  -u PCT        Utilisation below which cores may be given back (default 40)\n"
    "  -K MS         Calm time before one core is given back (default 50)\n"
    "  -n            Verify BPF programs without attaching the scheduler\n"
    "  -v            Print libbpf debug messages\n"
    "  -h            Display this help and exit\n";

static bool verbose;               /**< @c -v: print libbpf debug messages. */
static bool verify_only;           /**< @c -n: load and verify the BPF programs, then exit. */
static const char *feedback_path;  /**< @c -f: memtier feedback file, or NULL. */
static const char *side_path;      /**< @c -s: side-cores file to write, or NULL. */
static volatile int exit_requested; /**< Set by SIGINT/SIGTERM to leave the main loop. */

/**
 * @name What the loader last saw
 * @{
 */
static __u32 slo_cap;                     /**< Most cores memcached may own (@c -c, capped at the online CPUs). */
static __u32 slo_limit;                   /**< Cores memcached owns, as last read from @c slo_limit. */
static __u32 published_limit = (__u32)-1; /**< Value of ::slo_limit last written to the side-cores file; -1 = never. */
static __u32 feedback_seq;                /**< Sequence number of the last memtier sample forwarded. */
static __u32 feedback_p99_us;             /**< p99 (us) of the last sample forwarded; 0 = none. */
static __u32 feedback_slo_us;             /**< SLO (us) of the last sample forwarded; 0 = none. */
/** @} */

/**
 * @brief Count the online CPUs from /sys/devices/system/cpu/online.
 *
 * Parses the kernel's range list (for example "0-3,8-11").
 *
 * @return The number of online CPUs, at least 1; ::MAX_CPUS if the file cannot be opened.
 */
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

/**
 * @brief libbpf print callback: drops debug messages unless @c -v was given.
 *
 * @param[in] level  Message level.
 * @param[in] format printf-style format.
 * @param[in] args   Format arguments.
 * @return Number of characters written to stderr, or 0 if the message was dropped.
 */
static int libbpf_print_fn(enum libbpf_print_level level, const char *format,
                           va_list args) {
  if (level == LIBBPF_DEBUG && !verbose)
    return 0;
  return vfprintf(stderr, format, args);
}

/**
 * @brief SIGINT/SIGTERM handler: asks the main loop to detach and exit.
 *
 * @param[in] signo Signal number (unused).
 */
static void signal_handler(int signo) {
  (void)signo;
  exit_requested = 1;
}

/**
 * @brief Sum the per-CPU @c stats counters over all possible CPUs.
 *
 * A counter that cannot be read stays 0.
 *
 * @param[in]  skel   Loaded skeleton.
 * @param[out] totals Array of ::STAT_NR totals, indexed by the @c STAT_* values.
 */
static void read_stats(struct scx_dyn2 *skel, __u64 *totals) {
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

/**
 * @brief Open the BPF skeleton and prepare it for loading.
 *
 * Sets the CPU hotplug sequence number and initialises the sched_ext enums. Aborts the
 * program if the skeleton cannot be opened.
 *
 * @return The opened (not yet loaded) skeleton.
 */
static struct scx_dyn2 *open_scheduler(void) {
  struct scx_dyn2 *skel = scx_dyn2__open();

  SCX_BUG_ON(!skel, "Could not open scx_dyn2");
  skel->struct_ops.dyn_ops->hotplug_seq = scx_hotplug_seq();
  SCX_ENUM_INIT(skel);
  return skel;
}

/**
 * @brief The core count the kernel chose last period, from the @c slo_limit map.
 *
 * @param[in] skel Loaded skeleton.
 * @return The kernel's value, or the previous ::slo_limit if the map cannot be read.
 */
static __u32 read_limit(struct scx_dyn2 *skel) {
  __u32 key = 0, value = 0;

  if (bpf_map_lookup_elem(bpf_map__fd(skel->maps.slo_limit), &key, &value) < 0)
    return slo_limit;
  return value;
}

/**
 * @brief Write the number of cores not given to memcached to the @c -s file.
 *
 * The value is ::slo_cap - ::slo_limit (0 if memcached has them all). The runner reads it to
 * stop the spare side processes. The file is replaced atomically (write to @c FILE.tmp, then
 * rename), and ::published_limit is updated only on success, so a failed write is retried on
 * the next poll. Does nothing without @c -s.
 */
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
  if (rename(temporary, side_path) == 0)
    published_limit = slo_limit;
}

/**
 * @brief Forward the latest memtier sample to the kernel's safety net.
 *
 * Reads <tt>seq p99_us slo_us</tt> from the @c -f file and, if it is a new, valid sample
 * (non-zero @c seq and @c slo_us, @c seq different from the last one), stores it in the
 * @c slo_guard map and in the @c feedback_* globals for the report line. Does nothing without
 * @c -f or if the file cannot be read.
 *
 * @param[in] skel Loaded skeleton.
 */
static void read_feedback(struct scx_dyn2 *skel) {
  struct slo_guard_val guard;
  FILE *file;
  __u32 seq, p99_us, slo_us, key = 0;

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
  if (seq == 0 || slo_us == 0 || seq == feedback_seq)
    return;
  feedback_seq = seq;
  feedback_p99_us = p99_us;
  feedback_slo_us = slo_us;
  guard.p99_us = p99_us;
  guard.slo_us = slo_us;
  bpf_map_update_elem(bpf_map__fd(skel->maps.slo_guard), &key, &guard, BPF_ANY);
}

/**
 * @brief One loop iteration: feedback in, kernel's decision out.
 *
 * Forwards a new memtier sample, reads the kernel's core count, and rewrites the side-cores
 * file if that count differs from the one last published.
 *
 * @param[in] skel Loaded skeleton.
 */
static void poll_kernel(struct scx_dyn2 *skel) {
  read_feedback(skel);
  slo_limit = read_limit(skel);
  if (slo_limit != published_limit)
    publish_side();
}

/**
 * @brief Print one report line to stdout, in the format plot_cpus.py parses.
 *
 * Fields: runnable tasks per class, memcached's CPUs (@c slo_cpus, "-" if none) and count,
 * the last memtier sample, the controller's last period (delay in us, utilisation, lending,
 * period count), the cumulative @c stats counters, and @c dt_ms=100.
 *
 * @param[in] skel Loaded skeleton.
 */
static void report(struct scx_dyn2 *skel) {
  __u32 runnable[CLASS_NR] = {0};
  __u32 class, cpu, key = 0;
  __u64 totals[STAT_NR];
  struct ctrl_report_val ctrl = {0};
  char slo[MAX_CPUS * 4] = {0};
  int len = 0;

  for (class = 0; class < CLASS_NR; ++class)
    bpf_map_lookup_elem(bpf_map__fd(skel->maps.runnable), &class,
                        &runnable[class]);
  bpf_map_lookup_elem(bpf_map__fd(skel->maps.ctrl_report), &key, &ctrl);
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
         "delay_us=%llu util_pct=%u lend=%u periods=%llu "
         "enq_slo=%llu enq_side=%llu enq_other=%llu local=%llu "
         "batch_switches=%llu batch_jobs=%llu borrows=%llu preempts=%llu dt_ms=100\n",
         runnable[1], runnable[2], runnable[0], len ? slo : "-", slo_limit,
         feedback_p99_us, feedback_slo_us,
         (unsigned long long)(ctrl.delay_avg_ns / 1000), ctrl.util_pct, ctrl.lend,
         (unsigned long long)ctrl.periods, totals[1], totals[2], totals[0], totals[3],
         totals[4], totals[5], totals[6], totals[7]);
  fflush(stdout);
}

/**
 * @brief Parse the options, load and attach dyn-2, and poll it every 100 ms until exit.
 *
 * Options are clamped before load: the floor to [1, ::slo_cap], the controller period to at
 * least 100 us, the borrow slice to at least 10 us, and the calm time is converted to whole
 * controller periods (at least one). On exit, prints a final report line and the kernel's
 * exit reason.
 *
 * @param[in] argc Argument count.
 * @param[in] argv Arguments; see ::help_fmt.
 * @return 0 on a clean exit, after @c -n, or after @c -h; 1 if the scheduler exited with an
 *         error or an option was not recognised.
 */
int main(int argc, char **argv) {
  struct scx_dyn2 *skel;
  struct bpf_link *link = NULL;
  __u64 exit_code;
  int option;
  __u32 online;
  __u32 floor_cores = 1;
  __u32 borrow = 1, borrow_us = 200;
  __u32 batch_enabled = 1, batch_ms = 200;
  __u32 period_us = 1000, delay_hi_us = 50, delay_lo_us = 10;
  __u32 util_hi = 80, util_lo = 40, calm_ms = 50;

  libbpf_set_print(libbpf_print_fn);
  signal(SIGINT, signal_handler);
  signal(SIGTERM, signal_handler);

  optind = 1;
  online = count_online();
  slo_cap = online;
  skel = open_scheduler();
  while ((option = getopt(argc, argv, "nvhc:F:f:s:w:W:b:B:P:D:d:U:u:K:")) != -1) {
    __u32 managed;

    switch (option) {
    case 'c':
      managed = atoi(optarg);
      if (managed > 0 && managed < slo_cap)
        slo_cap = managed;
      break;
    case 'F':
      floor_cores = atoi(optarg);
      break;
    case 'f':
      feedback_path = optarg;
      break;
    case 's':
      side_path = optarg;
      break;
    case 'w':
      borrow = atoi(optarg) ? 1 : 0;
      break;
    case 'W':
      borrow_us = atoi(optarg);
      break;
    case 'b':
      batch_enabled = atoi(optarg) ? 1 : 0;
      break;
    case 'B':
      batch_ms = atoi(optarg);
      break;
    case 'P':
      period_us = atoi(optarg);
      break;
    case 'D':
      delay_hi_us = atoi(optarg);
      break;
    case 'd':
      delay_lo_us = atoi(optarg);
      break;
    case 'U':
      util_hi = atoi(optarg);
      break;
    case 'u':
      util_lo = atoi(optarg);
      break;
    case 'K':
      calm_ms = atoi(optarg);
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

  if (floor_cores < 1)
    floor_cores = 1;
  if (floor_cores > slo_cap)
    floor_cores = slo_cap;
  if (period_us < 100)
    period_us = 100;
  if (borrow_us < 10)
    borrow_us = 10;
  slo_limit = floor_cores;

  skel->rodata->slo_floor = floor_cores;
  skel->rodata->slo_cap = slo_cap;
  skel->rodata->borrow_on = borrow;
  skel->rodata->borrow_slice_ns = (__u64)borrow_us * 1000ULL;
  skel->rodata->batch_on = batch_enabled;
  skel->rodata->batch_ns = (__u64)batch_ms * 1000000ULL;
  skel->rodata->ctrl_period_ns = (__u64)period_us * 1000ULL;
  skel->rodata->ctrl_delay_hi_ns = (__u64)delay_hi_us * 1000ULL;
  skel->rodata->ctrl_delay_lo_ns = (__u64)delay_lo_us * 1000ULL;
  skel->rodata->ctrl_util_hi_pct = util_hi;
  skel->rodata->ctrl_util_lo_pct = util_lo;
  /* calm time -> whole controller periods, at least one */
  skel->rodata->ctrl_calm_periods =
      calm_ms * 1000 / period_us ? calm_ms * 1000 / period_us : 1;

  SCX_OPS_LOAD(skel, dyn_ops, scx_dyn2, uei);
  publish_side();
  if (verify_only) {
    printf("BPF scheduler programs verified without attachment\n");
    scx_dyn2__destroy(skel);
    return 0;
  }
  link = SCX_OPS_ATTACH(skel, dyn_ops, scx_dyn2);

  while (!exit_requested && !UEI_EXITED(skel, uei)) {
    poll_kernel(skel);
    report(skel);
    usleep(100 * 1000);
  }

  bpf_link__destroy(link);
  report(skel);
  exit_code = UEI_REPORT(skel, uei);
  scx_dyn2__destroy(skel);
  return exit_code ? 1 : 0;
}