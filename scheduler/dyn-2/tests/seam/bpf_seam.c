/* Includes the real BPF scheduler (dyn-2). A fake, single-threaded sched_ext kernel: maps, DSQs, cpumasks,
 * task storage. No logic of the scheduler lives here, only what the kernel would provide. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bpf_seam.h"
#include <scx/common.bpf.h>

/* ---- maps ---- */
struct fake_map { void *map; size_t vsize; u32 max; int percpu; unsigned char *data; };
static struct fake_map maps[16];
static unsigned nr_maps;
static s32 ctx_cpu;                  /* CPU the current callback runs on (per-CPU maps, SCX_DSQ_LOCAL) */

static void reg_map(void *map, size_t vsize, u32 max, int type) {
  struct fake_map *m = &maps[nr_maps++];
  m->map = map; m->vsize = vsize; m->max = max; m->percpu = type == BPF_MAP_TYPE_PERCPU_ARRAY;
  m->data = calloc((size_t)max * (m->percpu ? SEAM_NR_CPUS : 1), vsize);
}
void *bpf_map_lookup_elem(void *map, const void *key) {
  u32 k = *(const u32 *)key;
  for (unsigned i = 0; i < nr_maps; i++) {
    if (maps[i].map != map) continue;
    if (k >= maps[i].max) return NULL;
    size_t slot = maps[i].percpu ? (size_t)ctx_cpu * maps[i].max + k : k;
    return maps[i].data + slot * maps[i].vsize;
  }
  fprintf(stderr, "bpf_seam: lookup in an unregistered map\n");
  abort();
}
void *bpf_task_storage_get(void *map, struct task_struct *p, void *value, u64 flags) {
  (void)map; (void)value;
  if (!p->has_storage) {
    if (!(flags & BPF_LOCAL_STORAGE_GET_F_CREATE)) return NULL;
    memset(p->storage, 0, sizeof p->storage);
    p->has_storage = true;
  }
  return p->storage;
}
long bpf_strncmp(const char *s1, u32 n, const char *s2) { return strncmp(s1, s2, n); }

/* ---- CPUs ---- */
static u32 nr_cpu_ids_v = 8;
static struct cpumask online_mask, idle_mask;
static int cpumask_balance;
static u64 now_ns;
static unsigned kicks[SEAM_NR_CPUS], select_dfl_calls;
u64 bpf_ktime_get_ns(void) { return now_ns; }
u32 scx_bpf_nr_cpu_ids(void) { return nr_cpu_ids_v; }
const struct cpumask *scx_bpf_get_online_cpumask(void) { cpumask_balance++; return &online_mask; }
const struct cpumask *scx_bpf_get_idle_cpumask(void) { cpumask_balance++; return &idle_mask; }
void scx_bpf_put_cpumask(const struct cpumask *mask) { (void)mask; cpumask_balance--; }
bool bpf_cpumask_test_cpu(u32 cpu, const struct cpumask *mask) { return cpu < 64 && (mask->bits >> cpu & 1); }
u32 bpf_cpumask_weight(const struct cpumask *mask) { return (u32)__builtin_popcountll(mask->bits); }
bool scx_bpf_test_and_clear_cpu_idle(s32 cpu) {
  if (cpu < 0 || cpu >= 64 || !(idle_mask.bits >> cpu & 1)) return false;
  idle_mask.bits &= ~(1ULL << cpu);
  return true;
}
s32 scx_bpf_task_cpu(const struct task_struct *p) { return p->cpu; }
s32 scx_bpf_select_cpu_dfl(struct task_struct *p, s32 prev_cpu, u64 wake_flags, bool *is_idle) {
  (void)p; (void)wake_flags;
  select_dfl_calls++;
  *is_idle = false;
  return prev_cpu;
}
static unsigned preempt_kicks[SEAM_NR_CPUS];
void scx_bpf_kick_cpu(s32 cpu, u64 flags) {
  if (cpu < 0 || cpu >= 64) return;
  kicks[cpu]++;
  if (flags & SCX_KICK_PREEMPT) preempt_kicks[cpu]++;
}

/* ---- one bpf_timer ---- */
static int (*timer_cb)(void *map, int *key, struct bpf_timer *timer);
static struct bpf_timer *timer_obj;
static void *timer_map;
static unsigned timer_inits, timer_starts;
static u64 timer_period;
long bpf_timer_init(struct bpf_timer *timer, void *map, u64 flags) {
  (void)flags;
  timer_obj = timer; timer_map = map; timer_inits++;
  return 0;
}
long bpf_timer_set_callback(struct bpf_timer *timer, int (*cb)(void *map, int *key, struct bpf_timer *timer)) {
  if (timer != timer_obj) return -EINVAL;
  timer_cb = cb;
  return 0;
}
long bpf_timer_start(struct bpf_timer *timer, u64 nsecs, u64 flags) {
  (void)flags;
  if (timer != timer_obj || !timer_cb) return -EINVAL;
  timer_period = nsecs; timer_starts++;
  return 0;
}

/* ---- DSQs: the scheduler's (ids 0..127) and one local queue per CPU ---- */
#define QCAP 512
struct fake_q { struct task_struct *t[QCAP]; unsigned head, tail; bool created; };
static struct fake_q dsqs[128], locals[SEAM_NR_CPUS];
static struct seam_insert log_[4096];
static unsigned nr_log;
static void q_push(struct fake_q *q, struct task_struct *p) { if (q->tail < QCAP) q->t[q->tail++] = p; }
static struct fake_q *user_q(u64 id) { return id < 128 ? &dsqs[id] : NULL; }

void scx_bpf_dsq_insert(struct task_struct *p, u64 dsq_id, u64 slice, u64 enq_flags) {
  if (nr_log < 4096) log_[nr_log++] = (struct seam_insert){p, dsq_id, slice, enq_flags};
  if (dsq_id == SEAM_DSQ_LOCAL) { q_push(&locals[ctx_cpu], p); return; }
  if ((dsq_id & SEAM_DSQ_LOCAL_ON) == SEAM_DSQ_LOCAL_ON) { q_push(&locals[dsq_id & 63], p); return; }
  struct fake_q *q = user_q(dsq_id);
  if (q) q_push(q, p);
}
s32 scx_bpf_dsq_nr_queued(u64 dsq_id) { struct fake_q *q = user_q(dsq_id); return q ? (s32)(q->tail - q->head) : 0; }
bool scx_bpf_dsq_move_to_local(u64 dsq_id, u64 flags) {
  (void)flags;
  struct fake_q *q = user_q(dsq_id);
  if (!q || !q->created || q->head == q->tail) return false;
  q_push(&locals[ctx_cpu], q->t[q->head++]);
  return true;
}
s32 scx_bpf_create_dsq(u64 dsq_id, s32 node) {
  (void)node;
  struct fake_q *q = user_q(dsq_id);
  if (!q) return -EINVAL;
  if (q->created) return -EEXIST;
  q->created = true;
  return 0;
}

/* ---- the real scheduler, verbatim ---- */
#define DYN2_RODATA
#include "../../scx_dyn2.bpf.c"

/* ---- seam API ---- */
#define REG(m) reg_map(&(m), sizeof(*(m).value), (u32)(sizeof(*(m).max_entries) / sizeof(int)), \
                       (int)(sizeof(*(m).type) / sizeof(int)))
void bseam_reset(unsigned nr, uint64_t online) {
  for (unsigned i = 0; i < nr_maps; i++) free(maps[i].data);
  nr_maps = 0;
  REG(runnable); REG(cpu_class); REG(cpu_running); REG(kthread_last); REG(stats); REG(slo_limit);
  REG(slo_guard); REG(ctrl_report); REG(ctrl_timer);
  memset(batch_arm, 0, sizeof batch_arm);
  memset(assign_given, 0, sizeof assign_given);
  bseam_set_batch(1, 200000000ULL);
  /* the controller's own state and the rodata defaults, as at load */
  memset(&ctrl, 0, sizeof ctrl); memset(&ctrl_cfg, 0, sizeof ctrl_cfg);
  win_delay_sum = win_delay_cnt = win_busy_ns = 0; lend_ok = 0;
  slo_floor = 1; slo_cap = 0;
  bseam_set_ctrl(DYN2_PERIOD_NS, DYN2_DELAY_HI_NS, DYN2_DELAY_LO_NS, DYN2_UTIL_HI_PCT, DYN2_UTIL_LO_PCT,
                 DYN2_CALM_PERIODS);
  bseam_set_borrow(1, 200000ULL);
  timer_cb = NULL; timer_obj = NULL; timer_map = NULL; timer_inits = timer_starts = 0; timer_period = 0;
  memset(preempt_kicks, 0, sizeof preempt_kicks);
  nr_cpu_ids_v = nr; online_mask.bits = online; idle_mask.bits = 0;
  cpumask_balance = 0; now_ns = 0; select_dfl_calls = 0; nr_log = 0; ctx_cpu = 0;
  memset(kicks, 0, sizeof kicks);
  memset(dsqs, 0, sizeof dsqs);
  memset(locals, 0, sizeof locals);
  for (unsigned c = 0; c < SEAM_NR_CPUS; c++) bseam_set_running(c, SEAM_RUN_IDLE);
}
void bseam_set_online(uint64_t m) { online_mask.bits = m; }
void bseam_set_idle(uint64_t m) { idle_mask.bits = m; }
uint64_t bseam_idle(void) { return idle_mask.bits; }
void bseam_set_now(uint64_t ns) { now_ns = ns; }
void bseam_set_batch(u32 on, u64 ns) {
  batch_on = on;
  batch_ns = ns;
}
void bseam_set_maps(uint32_t lim, uint32_t flo) {
  u32 zero = 0;
  *(u32 *)bpf_map_lookup_elem(&slo_limit, &zero) = lim;
  slo_floor = flo;
}
void bseam_set_cap(uint32_t cap) { slo_cap = cap; }
void bseam_set_borrow(uint32_t on, uint64_t slice_ns) { borrow_on = on; borrow_slice_ns = slice_ns; }
void bseam_set_ctrl(uint64_t period, uint64_t hi, uint64_t lo, uint32_t uhi, uint32_t ulo, uint32_t calm) {
  ctrl_period_ns = period; ctrl_delay_hi_ns = hi; ctrl_delay_lo_ns = lo;
  ctrl_util_hi_pct = uhi; ctrl_util_lo_pct = ulo; ctrl_calm_periods = calm;
}
void bseam_set_guard(uint32_t p99, uint32_t slo) {
  u32 zero = 0;
  struct slo_guard_val *g = bpf_map_lookup_elem(&slo_guard, &zero);
  g->p99_us = p99; g->slo_us = slo;
}
void bseam_set_running(unsigned cpu, uint32_t what) {
  u32 k = cpu, *v = bpf_map_lookup_elem(&cpu_running, &k);
  if (v) *v = what;
}
void bseam_task_init(struct task_struct *p, int id, const char *comm, int32_t cpu, uint64_t allowed) {
  memset(p, 0, sizeof *p);
  strncpy(p->comm, comm, 15);
  p->id = id; p->cpu = cpu;
  p->allowed.bits = allowed;
  p->cpus_ptr = &p->allowed;
  p->nr_cpus_allowed = __builtin_popcountll(allowed);
}
void bseam_rename(struct task_struct *p, const char *comm) { memset(p->comm, 0, 16); strncpy(p->comm, comm, 15); }
void bseam_dsq_push(uint64_t dsq, struct task_struct *p) { struct fake_q *q = user_q(dsq); if (q) q_push(q, p); }

uint32_t bseam_classify(struct task_struct *p) { return classify(p); }
void bseam_assign_cores(void) { assign_cores(ASSIGN_FROM_INIT); }
int32_t bseam_init(void) { return dyn_init(); }
int32_t bseam_init_task(struct task_struct *p) { struct scx_init_task_args a = {0}; ctx_cpu = p->cpu; return dyn_init_task(p, &a); }
void bseam_runnable(struct task_struct *p) { ctx_cpu = p->cpu; dyn_runnable(p, 0); }
void bseam_quiescent(struct task_struct *p) { ctx_cpu = p->cpu; dyn_quiescent(p, 0); }
void bseam_running(struct task_struct *p) { ctx_cpu = p->cpu; dyn_running(p); }
void bseam_stopping(struct task_struct *p, bool r) { ctx_cpu = p->cpu; dyn_stopping(p, r); }
int32_t bseam_select_cpu(struct task_struct *p, int32_t prev) {
  ctx_cpu = prev >= 0 ? prev : 0;
  /* select_cpu's SCX_DSQ_LOCAL means "the CPU this returns": record it in the log only */
  unsigned before = nr_log;
  s32 cpu = dyn_select_cpu(p, prev, 0);
  if (nr_log > before && log_[before].dsq == SEAM_DSQ_LOCAL) {
    locals[ctx_cpu].tail--;                              /* undo the push on ctx_cpu ... */
    if (cpu >= 0 && cpu < 64) q_push(&locals[cpu], p);   /* ... it belongs to the chosen CPU */
  }
  return cpu;
}
void bseam_enqueue(struct task_struct *p, uint64_t f) { ctx_cpu = p->cpu; dyn_enqueue(p, f); }
void bseam_dispatch(int32_t cpu) { ctx_cpu = cpu; dyn_dispatch(cpu, NULL); }
void bseam_enqueue_on(struct task_struct *p, uint64_t f) { ctx_cpu = p->cpu; dyn_enqueue(p, f); }
uint32_t bseam_ctrl_tick(void) { ctx_cpu = 0; return ctrl_tick(); }
int bseam_fire_timer(void) {
  int key = 0;
  if (!timer_cb) return -1;
  ctx_cpu = 0;
  return timer_cb(timer_map, &key, timer_obj);
}

uint32_t bseam_cpu_class(unsigned cpu) { u32 k = cpu, *v = bpf_map_lookup_elem(&cpu_class, &k); return v ? *v : 99; }
uint32_t bseam_cpu_running(unsigned cpu) { u32 k = cpu, *v = bpf_map_lookup_elem(&cpu_running, &k); return v ? *v : 99; }
uint32_t bseam_limit(void) { u32 zero = 0; return *(u32 *)bpf_map_lookup_elem(&slo_limit, &zero); }
uint32_t bseam_lend_ok(void) { return lend_ok; }
void bseam_report(uint64_t *delay, uint32_t *util, uint32_t *lend, uint64_t *periods) {
  u32 zero = 0;
  struct ctrl_report_val *r = bpf_map_lookup_elem(&ctrl_report, &zero);
  *delay = r->delay_avg_ns; *util = r->util_pct; *lend = r->lend; *periods = r->periods;
}
unsigned bseam_timer_starts(void) { return timer_starts; }
uint64_t bseam_timer_period(void) { return timer_period; }
unsigned bseam_preempt_kicks(unsigned cpu) { return cpu < 64 ? preempt_kicks[cpu] : 0; }
uint32_t bseam_runnable_gauge(unsigned c) { u32 k = c, *v = bpf_map_lookup_elem(&runnable, &k); return v ? *v : 0; }
uint64_t bseam_stat(unsigned idx) {
  u64 sum = 0;
  for (s32 c = 0; c < SEAM_NR_CPUS; c++) { ctx_cpu = c; u32 k = idx; u64 *v = bpf_map_lookup_elem(&stats, &k); if (v) sum += *v; }
  return sum;
}
unsigned bseam_kicks(unsigned cpu) { return cpu < 64 ? kicks[cpu] : 0; }
unsigned bseam_select_dfl_calls(void) { return select_dfl_calls; }
unsigned bseam_inserts(struct seam_insert *out, unsigned max) {
  unsigned n = nr_log < max ? nr_log : max;
  memcpy(out, log_, n * sizeof *out);
  return nr_log;
}
unsigned bseam_dsq_len(uint64_t d) { return (unsigned)scx_bpf_dsq_nr_queued(d); }
bool bseam_dsq_created(uint64_t d) { struct fake_q *q = user_q(d); return q && q->created; }
unsigned bseam_local(unsigned cpu, struct task_struct **out, unsigned max) {
  struct fake_q *q = &locals[cpu];
  unsigned n = q->tail - q->head;
  for (unsigned i = 0; i < n && i < max; i++) out[i] = q->t[q->head + i];
  return n;
}
int bseam_cpumask_balance(void) { return cpumask_balance; }
void bseam_clear_kicks(void) { memset(kicks, 0, sizeof kicks); memset(preempt_kicks, 0, sizeof preempt_kicks); }
void bseam_clear_locals_and_log(void) { memset(locals, 0, sizeof locals); nr_log = 0; }