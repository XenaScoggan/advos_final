/* Reference implementation of the host-level SLO contract (tests/common/test_slo_contract.cc), with
 * dyn-1's documented semantics. It exists to prove the contract tests accept a correct policy and
 * REJECT broken ones: -DSLO_MUTANT=n builds a deliberately wrong variant (see CMakeLists.txt).
 * A real scheduler provides its own scheduler/<name>/include/slo_policy.h with the same three
 * functions, written in plain C (kernel typedefs u8/u32 are fine: host_bpf_compat.h provides them)
 * and included by BOTH its .bpf.c / loader and the tests, so that the tested code is the running code.
 */
#ifndef SLO_POLICY_H
#define SLO_POLICY_H
#ifndef SLO_MUTANT
#define SLO_MUTANT 0
#endif

enum { SLO_CLASS_OTHER = 0, SLO_CLASS_SLO = 1, SLO_CLASS_SIDE = 2};

/* comm is a kernel task name: NUL-terminated, at most 15 characters (16 bytes with the NUL). */
static __always_inline int slo_comm_eq(const char* a, const char* lit) {
    for (int i = 0; i < 16; i++) {
        char x = a[i];
        #if SLO_MUTANT == 5 /* mutant: case-insensitive */
            if (x >= 'A' && x <= 'Z') x = x - 'A' + 'a';
        #endif
        if (x != lit[i]) return 0;
        if (!lit[i]) return 1;
    }
    return 1;
}

static __always_inline int slo_comm_starts(const char *a, const char *prefix) {
  for (int i = 0; prefix[i]; i++) if (a[i] != prefix[i]) return 0;
  return 1;
}

static __always_inline u32 slo_classify(const char *comm) {
  if (slo_comm_eq(comm, "memcached") || slo_comm_starts(comm, "mc-")) return SLO_CLASS_SLO;
#if SLO_MUTANT == 1            /* mutant: side-load names matched as prefixes ("prx", "bfsX") */
  if (slo_comm_starts(comm, "pr") || slo_comm_starts(comm, "bc") || slo_comm_starts(comm, "bfs") ||
      slo_comm_starts(comm, "cc") || slo_comm_starts(comm, "sssp") || slo_comm_starts(comm, "tc"))
    return SLO_CLASS_SIDE;
#else
  if (slo_comm_eq(comm, "pr") || slo_comm_eq(comm, "pr_spmv") || slo_comm_eq(comm, "bc") ||
      slo_comm_eq(comm, "bfs") || slo_comm_eq(comm, "cc") || slo_comm_eq(comm, "cc_sv") ||
      slo_comm_eq(comm, "sssp") || slo_comm_eq(comm, "tc"))
    return SLO_CLASS_SIDE;
#endif
  return SLO_CLASS_OTHER;
}

/* One controller step: the SLO class owns `limit` cores out of `cap`; returns the next limit
 * from one latency sample. Violation grows it, plenty of slack shrinks it, never below 1 nor above cap. */
static __always_inline u32 slo_next_limit(u32 limit, u32 cap, u32 p99_us, u32 slo_us) {
  if (slo_us == 0) return limit;                         /* no usable SLO */
#if SLO_MUTANT == 2            /* mutant: inverted direction */
  if (p99_us < slo_us - slo_us / 5 && limit < cap) return limit + 1;
  if (p99_us >= slo_us - (slo_us * 2) / 5 && limit > 1) return limit - 1;
  return limit;
#else
  if (p99_us >= slo_us - slo_us / 5) {                   /* at or above 80 % of the SLO */
    if (limit < cap) limit++;
  } else if (p99_us < slo_us - (slo_us * 2) / 5) {       /* below 60 % of the SLO */
#if SLO_MUTANT == 4            /* mutant: no floor, the SLO class can lose every core */
    if (limit > 0) limit--;
#else
    if (limit > 1) limit--;
#endif
  }
  return limit;
#endif
}

/* online[c] != 0 if CPU c is online. Marks is_slo[c] = 1 for the first `limit` online CPUs (limit
 * clamped to [1, number of online CPUs]) and 0 for every other CPU, offline ones included. */
static __always_inline void slo_assign_cores(const u8 *online, u32 nr_cpus, u32 limit, u8 *is_slo) {
  u32 online_nr = 0, given = 0;
  for (u32 c = 0; c < nr_cpus; c++) if (online[c]) online_nr++;
  if (limit < 1) limit = 1;
  if (limit > online_nr) limit = online_nr;
  for (u32 i = 0; i < nr_cpus; i++) {
#if SLO_MUTANT == 6            /* mutant: the LAST online cpus become the SLO set */
    u32 c = nr_cpus - 1 - i;
#else
    u32 c = i;
#endif
#if SLO_MUTANT == 3            /* mutant: offline CPUs consume slots of the limit */
    if (given < limit) { is_slo[c] = online[c] ? 1 : 0; given++; } else is_slo[c] = 0;
#else
    if (online[c] && given < limit) { is_slo[c] = 1; given++; } else is_slo[c] = 0;
#endif
  }
}

#endif