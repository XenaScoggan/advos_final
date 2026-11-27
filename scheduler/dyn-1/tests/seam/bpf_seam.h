/* Handle on the REAL BPF scheduler (scheduler/dyn-1/scx_dyn1.bpf.c) compiled for the host. bpf_seam.c
 * includes it verbatim; every scx_bpf_* / bpf_* call lands in an in-memory fake kernel defined here.
 * Shared by the C seam and the C++ tests. */
#ifndef BPF_SEAM_H
#define BPF_SEAM_H
#include <stdbool.h>
#include <stdint.h>
#ifdef _cplusplus
extern "C" {
#endif

#define SEAM_NR_CPUS 64
struct cpumask { uint64_t bits; };

/* the fields of task_struct the scheduler reads, plus the fake's own bookkeeping */
struct task_struct {
  char comm[16];
  int32_t nr_cpus_allowed;
  const struct cpumask *cpus_ptr;
  /* fake-only */
  struct cpumask allowed;
  int32_t cpu;                    /* scx_bpf_task_cpu() */
  unsigned char storage[32];      /* task_ctx_stor */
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

/* ---- world ---- */
void bseam_reset(unsigned nr_cpu_ids, uint64_t online_mask);
void bseam_set_online(uint64_t mask);
void bseam_set_idle(uint64_t mask);
uint64_t bseam_idle(void);
void bseam_set_now(uint64_t ns);
void bseam_set_maps(uint32_t slo_limit, uint32_t slo_floor);   /* what the loader writes */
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

/* ---- what the scheduler did ---- */
uint32_t bseam_cpu_class(unsigned cpu);
uint32_t bseam_runnable_gauge(unsigned cls);
uint64_t bseam_stat(unsigned idx);                             /* summed over CPUs */
unsigned bseam_kicks(unsigned cpu);
unsigned bseam_select_dfl_calls(void);
unsigned bseam_inserts(struct seam_insert *out, unsigned max);
unsigned bseam_dsq_len(uint64_t dsq);
bool bseam_dsq_created(uint64_t dsq);
unsigned bseam_local(unsigned cpu, struct task_struct **out, unsigned max);
int bseam_cpumask_balance(void);
void bseam_clear_locals_and_log(void);                        /* forget what already ran */                               /* get_*_cpumask minus put_cpumask */

#ifdef _cplusplus
}
#endif
#endif