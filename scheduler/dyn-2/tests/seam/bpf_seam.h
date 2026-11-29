/* Handle on the REAL BPF scheduler (scheduler/dyn-2/scx_dyn2.bpf.c) compiled for the host. bpf_seam.c
 * includes it verbatim; every scx_bpf_* / bpf_* call lands in an in-memory fake kernel defined here.
 * Shared by the C seam and the C++ tests. */
#ifndef BPF_SEAM_H
#define BPF_SEAM_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SEAM_NR_CPUS 64
struct cpumask { uint64_t bits; };

/* the fields of task_struct the scheduler reads, plus the fake's own bookkeeping */
struct task_struct {
  char comm[16];
  int32_t nr_cpus_allowed;
  const struct cpumask *cpus_ptr;
  struct { uint64_t slice; } scx;   /* p->scx.slice: the borrow slice is written here */
  /* fake-only */
  struct cpumask allowed;
  int32_t cpu;                    /* scx_bpf_task_cpu() */
  unsigned char storage[64] __attribute__((aligned(8)));  /* task_ctx_stor */
  bool has_storage;
  int id;
};

struct seam_insert { struct task_struct *p; uint64_t dsq; uint64_t slice; uint64_t flags; };

/* DSQ ids as the scheduler uses them, and the built-in ones as this fake encodes them */
#define SEAM_DSQ_OTHER 0
#define SEAM_DSQ_SLO 1
#define SEAM_DSQ_SIDE 2
#define SEAM_DSQ_KTHREAD(cpu) (64ULL + (cpu))
#define SEAM_DSQ_LOCAL ((1ULL << 63) | 2)
#define SEAM_DSQ_LOCAL_ON ((1ULL << 63) | (1ULL << 62))
#define SEAM_ENQ_WAKEUP (1ULL << 0)
enum { SEAM_CLASS_OTHER = 0, SEAM_CLASS_SLO = 1, SEAM_CLASS_SIDE = 2 };
enum { SEAM_RUN_IDLE = 3, SEAM_RUN_LEAVING = 4 };
enum { SEAM_STAT_BORROW = 6, SEAM_STAT_PREEMPT = 7 };

/* ---- world ---- */
void bseam_reset(unsigned nr_cpu_ids, uint64_t online_mask);
void bseam_set_online(uint64_t mask);
void bseam_set_idle(uint64_t mask);
uint64_t bseam_idle(void);
void bseam_set_now(uint64_t ns);
void bseam_set_maps(uint32_t slo_limit, uint32_t slo_floor);   /* slo_limit map + floor rodata */
void bseam_set_cap(uint32_t cap);                              /* rodata slo_cap (loader -c) */
void bseam_set_borrow(uint32_t on, uint64_t slice_ns);         /* rodata borrow_on / borrow_slice_ns */
void bseam_set_ctrl(uint64_t period_ns, uint64_t delay_hi_ns, uint64_t delay_lo_ns,
                    uint32_t util_hi, uint32_t util_lo, uint32_t calm_periods);
void bseam_set_guard(uint32_t p99_us, uint32_t slo_us);        /* slo_guard map (loader -f) */
void bseam_set_running(unsigned cpu, uint32_t what);           /* cpu_running map */
void bseam_set_batch(uint32_t enabled, uint64_t cooldown_ns);
void bseam_task_init(struct task_struct *p, int id, const char *comm, int32_t cpu, uint64_t allowed);
void bseam_rename(struct task_struct *p, const char *comm);
void bseam_dsq_push(uint64_t dsq, struct task_struct *p);      /* pre-fill a queue */

/* ---- the scheduler's own code ---- */
uint32_t bseam_classify(struct task_struct *p);
void bseam_assign_cores(void);
int32_t bseam_init(void);                                      /* dyn_init */
int32_t bseam_init_task(struct task_struct *p);
void bseam_runnable(struct task_struct *p);
void bseam_quiescent(struct task_struct *p);
void bseam_running(struct task_struct *p);
void bseam_stopping(struct task_struct *p, bool runnable);
int32_t bseam_select_cpu(struct task_struct *p, int32_t prev_cpu);
void bseam_enqueue(struct task_struct *p, uint64_t enq_flags);
void bseam_dispatch(int32_t cpu);
void bseam_enqueue_on(struct task_struct *p, uint64_t enq_flags); /* enqueue with ctx = p->cpu */
uint32_t bseam_ctrl_tick(void);                                /* one controller period (ctrl_tick) */
int bseam_fire_timer(void);                                    /* the armed timer callback; -1 if none */

/* ---- what the scheduler did ---- */
uint32_t bseam_cpu_class(unsigned cpu);
uint32_t bseam_cpu_running(unsigned cpu);
uint32_t bseam_limit(void);                                    /* slo_limit map */
uint32_t bseam_lend_ok(void);
void bseam_report(uint64_t *delay_ns, uint32_t *util, uint32_t *lend, uint64_t *periods);
unsigned bseam_timer_starts(void);
uint64_t bseam_timer_period(void);
uint32_t bseam_runnable_gauge(unsigned cls);
uint64_t bseam_stat(unsigned idx);                             /* summed over CPUs */
unsigned bseam_kicks(unsigned cpu);
unsigned bseam_preempt_kicks(unsigned cpu);            /* kicks with SCX_KICK_PREEMPT */
unsigned bseam_select_dfl_calls(void);
unsigned bseam_inserts(struct seam_insert *out, unsigned max);
unsigned bseam_dsq_len(uint64_t dsq);
bool bseam_dsq_created(uint64_t dsq);
unsigned bseam_local(unsigned cpu, struct task_struct **out, unsigned max);
int bseam_cpumask_balance(void);
void bseam_clear_kicks(void);                                  /* forget the kicks so far (e.g. attach's) */
void bseam_clear_locals_and_log(void);                        /* forget what already ran */                               /* get_*_cpumask minus put_cpumask */

#ifdef __cplusplus
}
#endif
#endif