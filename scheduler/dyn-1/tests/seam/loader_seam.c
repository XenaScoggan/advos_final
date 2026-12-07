/* Includes the real loader. Do not add logic here: it is plumbing between the real code and the tests. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <getopt.h>

#include "loader_seam.h"

/* ---- fake world -------------------------------------------------------------------------------- */
enum { FD_LIMIT = 1, FD_RUNNABLE, FD_CPU_CLASS, FD_STATS };
#define FAKE_MAX_CPUS 64
#define FAKE_PERCPU 16
static unsigned fake_limit, fake_limit_writes;
static unsigned fake_runnable[3], fake_cpu_class[FAKE_MAX_CPUS];
static unsigned long long fake_stats[6][FAKE_PERCPU];
static int fake_possible_cpus = 8, fake_iterations, fake_iter_done;
static unsigned fake_loads, fake_attaches, fake_destroys, fake_sleeps;
static const char *fake_online_file;
static const char *fake_stat_file;
static unsigned long long fake_now_ms = 100000;
static int fake_link_object;

int seam_possible_cpus_value(void) { return fake_possible_cpus; }
int seam_link_destroyed(void) { fake_destroys++; return 0; }
int seam_note_load(void) { fake_loads++; return 0; }
struct bpf_link* seam_note_attach(void) { fake_attaches++; return (struct bpf_link *)&fake_link_object; }
int seam_loop_should_exit(void) { return fake_iter_done++ >= fake_iterations; }

int seam_map_update(int fd, const void* key, const void* value) {
    (void)key;
    if (fd == FD_LIMIT) { fake_limit = *(const unsigned *)value; fake_limit_writes++; return 0; }
    return -1;
}

int seam_map_lookup(int fd, const void *key, void *value) {
  unsigned k = *(const unsigned *)key;
  switch (fd) {
  case FD_RUNNABLE:  if (k >= 3) return -1; *(unsigned *)value = fake_runnable[k]; return 0;
  case FD_CPU_CLASS: if (k >= FAKE_MAX_CPUS) return -1; *(unsigned *)value = fake_cpu_class[k]; return 0;
  case FD_STATS:
    if (k >= 6) return -1;
    memcpy(value, fake_stats[k], sizeof(unsigned long long) * (size_t)fake_possible_cpus);
    return 0;
  }
  return -1;
}

static FILE* seam_fopen(const char *path, const char *mode) {
  if (fake_online_file && strcmp(path, "/sys/devices/system/cpu/online") == 0) return fopen(fake_online_file, mode);
  /* Host /proc/stat would make shedding depend on this machine. Tests publish their own. */
  if (strcmp(path, "/proc/stat") == 0) return fake_stat_file ? fopen(fake_stat_file, mode) : NULL;
  return fopen(path, mode);
}

static int seam_usleep(unsigned usec) { (void)usec; fake_sleeps++; return 0; }

static int seam_clock_gettime(clockid_t clk, struct timespec *ts) {
  (void)clk;
  if (!ts) return -1;
  ts->tv_sec = (time_t)(fake_now_ms / 1000);
  ts->tv_nsec = (long)(fake_now_ms % 1000) * 1000000L;
  return 0;
}

/* ---- the real loader, verbatim ---------------------------------------------------------------- */
#define fopen seam_fopen
#define usleep seam_usleep
#define clock_gettime seam_clock_gettime
#define main dyn1_real_main
#include "../../scx_dyn1.c"
#undef main
#undef usleep
#undef clock_gettime
#undef fopen

/* the skeleton: one fake object with the five maps */
static struct scx_dyn1_ops fake_ops;
static struct scx_dyn1__rodata fake_rodata = {1, 200000000ULL, 0};
static struct bpf_map fake_map[4] = {{FD_LIMIT}, {FD_RUNNABLE}, {FD_CPU_CLASS}, {FD_STATS}};
static struct scx_dyn1 fake_skel = {
    .rodata = &fake_rodata,
    .struct_ops = {&fake_ops},
    .maps = {&fake_map[0], &fake_map[1], &fake_map[2], &fake_map[3]},
};
struct scx_dyn1 *scx_dyn1__open(void) { return &fake_skel; }
void scx_dyn1__destroy(struct scx_dyn1 *skel) { (void)skel; }

/* ---- seam API --------------------------------------------------------------------------------- */
void seam_reset(void) {
  verbose = false; verify_only = false;
  p99_sampling_enabled = true;
  policy_p99_sampling = true;
  minimum_use_util = false;
  shedding_check_p99 = true;
  rise_enabled = true;
  feedback_path = NULL; side_path = NULL;
  feedback_seq = feedback_p99_us = feedback_slo_us = 0;
  memset(p99_window, 0, sizeof p99_window); p99_window_len = 0;
  slo_limit = slo_cap = slo_floor = slo_half = 0;
  min_level_nr = 0;
  exit_requested = 0;
  fake_limit = fake_limit_writes = 0;
  fake_rodata.slo_floor = 0;
  memset(fake_runnable, 0, sizeof fake_runnable);
  memset(fake_cpu_class, 0, sizeof fake_cpu_class);
  memset(fake_stats, 0, sizeof fake_stats);
  fake_possible_cpus = 8; fake_iterations = 0; fake_iter_done = 0;
  fake_loads = fake_attaches = fake_destroys = fake_sleeps = 0;
  fake_online_file = NULL;
  fake_stat_file = NULL;
  fake_now_ms = 100000;
  last_shed_ms = 0;
  idle_ready_ms = 0;
  idle_init(80, 60);
  memset(stat_valid, 0, sizeof stat_valid);
  stat_epoch = idle_epoch;
}
int seam_main(int argc, char **argv) {
  /* glibc getopt keeps state that points into the previous argv; a real process parses only once */
  char *blank[] = {(char *)"seam", NULL};
  optind = 0;
  (void)getopt(1, blank, "");
  return dyn1_real_main(argc, argv);
}
void seam_read_feedback(void) {
  /* One controller tick. The real loop sleeps 10 ms between decisions. */
  fake_now_ms += 10;
  read_feedback(&fake_skel);
}
void seam_report(void) { report(&fake_skel); }
void seam_state_get(struct seam_loader_state *out) {
  out->limit = slo_limit; out->cap = slo_cap; out->floor = slo_floor; out->half = slo_half;
  out->feedback_seq = feedback_seq; out->feedback_p99_us = feedback_p99_us; out->feedback_slo_us = feedback_slo_us;
  out->window[0] = p99_window[0];
  out->window_len = p99_window_len;
}
void seam_set_possible_cpus(int n) { fake_possible_cpus = n > FAKE_PERCPU ? FAKE_PERCPU : n; }
void seam_set_online_file(const char *path) { fake_online_file = path; }
void seam_set_stat_file(const char *path) { fake_stat_file = path; }
void seam_set_loop_iterations(int n) { fake_iterations = n; fake_iter_done = 0; }
void seam_set_runnable(unsigned cls, unsigned value) { if (cls < 3) fake_runnable[cls] = value; }
void seam_set_cpu_class(unsigned cpu, unsigned cls) { if (cpu < FAKE_MAX_CPUS) fake_cpu_class[cpu] = cls; }
void seam_set_stat(unsigned idx, unsigned cpu, unsigned long long value) {
  if (idx < 6 && cpu < FAKE_PERCPU) fake_stats[idx][cpu] = value;
}
unsigned seam_limit_map(void) { return fake_limit; }
unsigned seam_floor_map(void) { return fake_rodata.slo_floor; }
unsigned seam_limit_writes(void) { return fake_limit_writes; }
unsigned seam_loads(void) { return fake_loads; }
unsigned seam_attaches(void) { return fake_attaches; }
unsigned seam_link_destroys(void) { return fake_destroys; }
unsigned seam_sleeps(void) { return fake_sleeps; }