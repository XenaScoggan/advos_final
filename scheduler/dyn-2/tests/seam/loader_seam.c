/* Includes the real loader. Do not add logic here: it is plumbing between the real code and the tests. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <getopt.h>

#include "loader_seam.h"

/* ---- fake world -------------------------------------------------------------------------------- */
enum { FD_LIMIT = 1, FD_RUNNABLE, FD_CPU_CLASS, FD_STATS, FD_GUARD, FD_REPORT };
#define FAKE_MAX_CPUS 64
#define FAKE_PERCPU 16
#define FAKE_STATS 8
static unsigned fake_limit;
static unsigned fake_guard[2], fake_guard_writes;
static unsigned long long fake_report_delay, fake_report_periods;
static unsigned fake_report_util, fake_report_lend;
static unsigned fake_runnable[3], fake_cpu_class[FAKE_MAX_CPUS];
static unsigned long long fake_stats[FAKE_STATS][FAKE_PERCPU];
static int fake_possible_cpus = 8, fake_iterations, fake_iter_done;
static unsigned fake_loads, fake_attaches, fake_destroys, fake_sleeps;
static const char *fake_online_file;
static int fake_link_object;

int seam_possible_cpus_value(void) { return fake_possible_cpus; }
int seam_link_destroyed(void) { fake_destroys++; return 0; }
int seam_note_load(void) { fake_loads++; return 0; }
struct bpf_link* seam_note_attach(void) { fake_attaches++; return (struct bpf_link *)&fake_link_object; }
int seam_loop_should_exit(void) { return fake_iter_done++ >= fake_iterations; }

int seam_map_update(int fd, const void* key, const void* value) {
  (void)key;
  if (fd == FD_GUARD) {
    memcpy(fake_guard, value, sizeof fake_guard);
    fake_guard_writes++;
    return 0;
  }
  return -1;  /* the loader writes no other map: the kernel owns slo_limit */
}

int seam_map_lookup(int fd, const void *key, void *value) {
  unsigned k = *(const unsigned *)key;
  switch (fd) {
  case FD_LIMIT:     if (k != 0) return -1; *(unsigned *)value = fake_limit; return 0;
  case FD_RUNNABLE:  if (k >= 3) return -1; *(unsigned *)value = fake_runnable[k]; return 0;
  case FD_CPU_CLASS: if (k >= FAKE_MAX_CPUS) return -1; *(unsigned *)value = fake_cpu_class[k]; return 0;
  case FD_STATS:
    if (k >= FAKE_STATS) return -1;
    memcpy(value, fake_stats[k], sizeof(unsigned long long) * (size_t)fake_possible_cpus);
    return 0;
  case FD_REPORT: {
    unsigned long long *u64s = value;
    unsigned *u32s = (unsigned *)(u64s + 2);
    if (k != 0) return -1;
    u64s[0] = fake_report_delay; u64s[1] = fake_report_periods;
    u32s[0] = fake_limit; u32s[1] = fake_report_util; u32s[2] = fake_report_lend; u32s[3] = 0;
    return 0;
  }
  }
  return -1;
}

static FILE* seam_fopen(const char *path, const char *mode) {
  if (fake_online_file && strcmp(path, "/sys/devices/system/cpu/online") == 0) return fopen(fake_online_file, mode);
  return fopen(path, mode);
}

static int seam_usleep(unsigned usec) { (void)usec; fake_sleeps++; return 0; }

/* ---- the real loader, verbatim ---------------------------------------------------------------- */
#define fopen seam_fopen
#define usleep seam_usleep
#define main dyn2_real_main
#include "../../scx_dyn2.c"
#undef main
#undef usleep
#undef fopen

/* the skeleton: one fake object with the six maps */
static struct scx_dyn2_ops fake_ops;
static struct scx_dyn2__rodata fake_rodata;
static struct bpf_map fake_map[6] = {{FD_LIMIT}, {FD_RUNNABLE}, {FD_CPU_CLASS}, {FD_STATS}, {FD_GUARD}, {FD_REPORT}};
static struct scx_dyn2 fake_skel = {
    .rodata = &fake_rodata,
    .struct_ops = {&fake_ops},
    .maps = {&fake_map[0], &fake_map[1], &fake_map[2], &fake_map[3], &fake_map[4], &fake_map[5]},
};
struct scx_dyn2 *scx_dyn2__open(void) { return &fake_skel; }
void scx_dyn2__destroy(struct scx_dyn2 *skel) { (void)skel; }

/* ---- seam API --------------------------------------------------------------------------------- */
void seam_reset(void) {
  verbose = false; verify_only = false;
  feedback_path = NULL; side_path = NULL;
  feedback_seq = feedback_p99_us = feedback_slo_us = 0;
  slo_limit = slo_cap = 0;
  published_limit = (__u32)-1;
  exit_requested = 0;
  memset(&fake_rodata, 0, sizeof fake_rodata);
  fake_limit = 0;
  memset(fake_guard, 0, sizeof fake_guard); fake_guard_writes = 0;
  fake_report_delay = fake_report_periods = 0; fake_report_util = fake_report_lend = 0;
  memset(fake_runnable, 0, sizeof fake_runnable);
  memset(fake_cpu_class, 0, sizeof fake_cpu_class);
  memset(fake_stats, 0, sizeof fake_stats);
  fake_possible_cpus = 8; fake_iterations = 0; fake_iter_done = 0;
  fake_loads = fake_attaches = fake_destroys = fake_sleeps = 0;
  fake_online_file = NULL;
}
int seam_main(int argc, char **argv) {
  /* glibc getopt keeps state that points into the previous argv; a real process parses only once */
  char *blank[] = {(char *)"seam", NULL};
  optind = 0;
  (void)getopt(1, blank, "");
  return dyn2_real_main(argc, argv);
}
void seam_poll(void) { poll_kernel(&fake_skel); }
void seam_report(void) { report(&fake_skel); }
void seam_state_get(struct seam_loader_state *out) {
  out->limit = slo_limit; out->cap = slo_cap;
  out->feedback_seq = feedback_seq; out->feedback_p99_us = feedback_p99_us; out->feedback_slo_us = feedback_slo_us;
}
void seam_rodata_get(struct seam_rodata *out) {
  out->batch_on = fake_rodata.batch_on; out->batch_ns = fake_rodata.batch_ns;
  out->slo_floor = fake_rodata.slo_floor; out->slo_cap = fake_rodata.slo_cap;
  out->period_ns = fake_rodata.ctrl_period_ns;
  out->delay_hi_ns = fake_rodata.ctrl_delay_hi_ns; out->delay_lo_ns = fake_rodata.ctrl_delay_lo_ns;
  out->util_hi = fake_rodata.ctrl_util_hi_pct; out->util_lo = fake_rodata.ctrl_util_lo_pct;
  out->calm_periods = fake_rodata.ctrl_calm_periods;
  out->borrow_on = fake_rodata.borrow_on; out->borrow_slice_ns = fake_rodata.borrow_slice_ns;
}
void seam_set_possible_cpus(int n) { fake_possible_cpus = n > FAKE_PERCPU ? FAKE_PERCPU : n; }
void seam_set_online_file(const char *path) { fake_online_file = path; }
void seam_set_loop_iterations(int n) { fake_iterations = n; fake_iter_done = 0; }
void seam_set_runnable(unsigned cls, unsigned value) { if (cls < 3) fake_runnable[cls] = value; }
void seam_set_cpu_class(unsigned cpu, unsigned cls) { if (cpu < FAKE_MAX_CPUS) fake_cpu_class[cpu] = cls; }
void seam_set_stat(unsigned idx, unsigned cpu, unsigned long long value) {
  if (idx < FAKE_STATS && cpu < FAKE_PERCPU) fake_stats[idx][cpu] = value;
}
void seam_set_kernel_limit(unsigned limit) { fake_limit = limit; }
void seam_set_ctrl_report(unsigned long long delay_ns, unsigned util, unsigned lend, unsigned long long periods) {
  fake_report_delay = delay_ns; fake_report_util = util; fake_report_lend = lend; fake_report_periods = periods;
}
unsigned seam_guard_p99(void) { return fake_guard[0]; }
unsigned seam_guard_slo(void) { return fake_guard[1]; }
unsigned seam_guard_writes(void) { return fake_guard_writes; }
unsigned seam_loads(void) { return fake_loads; }
unsigned seam_attaches(void) { return fake_attaches; }
unsigned seam_link_destroys(void) { return fake_destroys; }
unsigned seam_sleeps(void) { return fake_sleeps; }