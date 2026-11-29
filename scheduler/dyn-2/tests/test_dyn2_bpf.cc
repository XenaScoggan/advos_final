// dyn-2's BPF scheduler (scx_dyn2.bpf.c) run on the host against a fake sched_ext kernel (seam/bpf_seam.c).
// Ported from dyn-1's test_dyn1_bpf.cc, with borrowing OFF: then dyn-2 must place and queue tasks exactly
// like dyn-1 (who is who, which CPUs memcached owns, that the two classes never share a core). The core
// count here is set the way the in-kernel controller sets it: write slo_limit, then assign_cores().
// The controller itself and borrowing are tested in test_dyn2_ctrl_bpf.cc and test_dyn2_borrow_bpf.cc.
// Everything runs the real BPF source; only the kernel underneath is fake (single-threaded, no verifier).
#include <gtest/gtest.h>
#include <random>
#include <set>
#include <string>
#include <vector>
extern "C"{
    #include "bpf_seam.h"
}

namespace {
    constexpr uint64_t kMs = 1000000ULL;
    constexpr uint64_t kSlice = 1 * kMs;    // DYN_SLICE_NS
    constexpr uint64_t kBatch = 200 * kMs;  // KTHREAD_BATCH_NS

    uint64_t cpus(std::initializer_list<int> l) { uint64_t m = 0; for (int c : l) m |= 1ULL << c; return m; }
    uint64_t first(unsigned n) { return n >= 64 ? ~0ULL : (1ULL << n) - 1; }
    std::vector<int> slo_cpus(unsigned nr) {
        std::vector<int> v;
        for (unsigned c = 0; c < nr; c++) if (bseam_cpu_class(c) == SEAM_CLASS_SLO) v.emplace_back((int)c);
        return v;
    }

    std::vector<seam_insert> inserts() {
        std::vector<seam_insert> v(4096);
        v.resize(std::min(4096u, bseam_inserts(v.data(), 4096)));
        return v;
    }

    std::vector<task_struct *> local(unsigned cpu) {
        std::vector<task_struct *> v(512);
        v.resize(std::min(512u, bseam_local(cpu, v.data(), 512)));
        return v;
    }
} // namespace

class Dyn2Bpf : public ::testing::Test {
 protected:
  // An 8-CPU machine, all online, floor 2; the controller starts memcached at the floor.
  void SetUp() override { boot(8, first(8), 2, 2); }
  // Attach with `floor`, then let "the controller" move memcached to `limit` cores.
  void boot(unsigned nr, uint64_t online, uint32_t limit, uint32_t floor) {
    bseam_reset(nr, online);
    bseam_set_borrow(0, 200000ULL);   // dyn-1 parity
    floor_ = floor;
    bseam_set_maps(0, floor);
    ASSERT_EQ(bseam_init(), 0);
    if (limit != bseam_limit()) set_limit(limit);
  }
  void set_limit(uint32_t limit) { bseam_set_maps(limit, floor_); bseam_assign_cores(); }
  uint32_t floor_ = 1;
  task_struct *task(const char *comm, int32_t cpu = 0, uint64_t allowed = first(8)) {
    tasks_.emplace_back(new task_struct);
    task_struct *p = tasks_.back().get();
    bseam_task_init(p, (int)tasks_.size(), comm, cpu, allowed);
    EXPECT_EQ(bseam_init_task(p), 0);
    return p;
  }
  void TearDown() override { EXPECT_EQ(bseam_cpumask_balance(), 0) << "a get_*_cpumask() was never put back"; }
  std::vector<std::unique_ptr<task_struct>> tasks_;
};

// ====================================================================== who is who (classify)
class Dyn2Classify : public Dyn2Bpf, public ::testing::WithParamInterface<std::pair<const char *, uint32_t>> {};
TEST_P(Dyn2Classify, MatchesTheReadmeTable) {
  task_struct *p = task(GetParam().first);
  EXPECT_EQ(bseam_classify(p), GetParam().second) << "comm '" << GetParam().first << "'";
}
INSTANTIATE_TEST_SUITE_P(Comms, Dyn2Classify, ::testing::Values(
    // SLO: memcached and every mc-* thread
    std::make_pair("memcached", (uint32_t)SEAM_CLASS_SLO), std::make_pair("mc-worker", (uint32_t)SEAM_CLASS_SLO),
    std::make_pair("mc-lrumaint", (uint32_t)SEAM_CLASS_SLO), std::make_pair("mc-", (uint32_t)SEAM_CLASS_SLO),
    // side: the GAPBS kernels, exact names
    std::make_pair("pr", (uint32_t)SEAM_CLASS_SIDE), std::make_pair("pr_spmv", (uint32_t)SEAM_CLASS_SIDE),
    std::make_pair("bc", (uint32_t)SEAM_CLASS_SIDE), std::make_pair("bfs", (uint32_t)SEAM_CLASS_SIDE),
    std::make_pair("cc", (uint32_t)SEAM_CLASS_SIDE), std::make_pair("cc_sv", (uint32_t)SEAM_CLASS_SIDE),
    std::make_pair("sssp", (uint32_t)SEAM_CLASS_SIDE), std::make_pair("tc", (uint32_t)SEAM_CLASS_SIDE),
    // other: monitoring, launchers before exec, near misses
    std::make_pair("ssh", (uint32_t)SEAM_CLASS_OTHER), std::make_pair("perf", (uint32_t)SEAM_CLASS_OTHER),
    std::make_pair("mpstat", (uint32_t)SEAM_CLASS_OTHER), std::make_pair("taskset", (uint32_t)SEAM_CLASS_OTHER),
    std::make_pair("sudo", (uint32_t)SEAM_CLASS_OTHER), std::make_pair("stdbuf", (uint32_t)SEAM_CLASS_OTHER),
    std::make_pair("scx_dyn-2", (uint32_t)SEAM_CLASS_OTHER), std::make_pair("memtier_benchm", (uint32_t)SEAM_CLASS_OTHER),
    std::make_pair("kworker/0:1", (uint32_t)SEAM_CLASS_OTHER), std::make_pair("memcachedx", (uint32_t)SEAM_CLASS_OTHER),
    std::make_pair("Memcached", (uint32_t)SEAM_CLASS_OTHER), std::make_pair("mc", (uint32_t)SEAM_CLASS_OTHER),
    std::make_pair("mcx", (uint32_t)SEAM_CLASS_OTHER), std::make_pair("prx", (uint32_t)SEAM_CLASS_OTHER),
    std::make_pair("pr_", (uint32_t)SEAM_CLASS_OTHER), std::make_pair("bfs2", (uint32_t)SEAM_CLASS_OTHER),
    std::make_pair("tcp", (uint32_t)SEAM_CLASS_OTHER), std::make_pair("", (uint32_t)SEAM_CLASS_OTHER)));

// ====================================================================== core split (assign_cores)
TEST_F(Dyn2Bpf, InitCreatesTheThreeClassQueuesAndOneKthreadBatchPerCpu) {
  for (uint64_t d : {(uint64_t)SEAM_DSQ_SLO, (uint64_t)SEAM_DSQ_SIDE, (uint64_t)SEAM_DSQ_OTHER}) EXPECT_TRUE(bseam_dsq_created(d)) << d;
  for (unsigned c = 0; c < 64; c++) EXPECT_TRUE(bseam_dsq_created(SEAM_DSQ_KTHREAD(c))) << c;
}

TEST_F(Dyn2Bpf, InitRefusesMoreThanSixtyFourCpus) {
  bseam_reset(65, ~0ULL);
  bseam_set_maps(2, 2);
  EXPECT_EQ(bseam_init(), -E2BIG);
}

TEST_F(Dyn2Bpf, InitStartsMemcachedAtTheFloor) {
  EXPECT_EQ(slo_cpus(8), (std::vector<int>{0, 1}));
  for (unsigned c = 2; c < 8; c++) EXPECT_EQ(bseam_cpu_class(c), (uint32_t)SEAM_CLASS_SIDE) << c;
}

TEST_F(Dyn2Bpf, TheFirstNOnlineCpusAreMemcachedsAndTheRestTheSideLoads) {
  for (uint32_t n = 2; n <= 8; n++) {
    bseam_set_maps(n, 2);
    bseam_assign_cores();
    std::vector<int> want;
    for (uint32_t c = 0; c < n; c++) want.push_back((int)c);
    EXPECT_EQ(slo_cpus(8), want) << "limit " << n;
  }
}

TEST_F(Dyn2Bpf, OfflineSmtSiblingsAreSkippedAndBelongToNobody) {
  boot(8, cpus({0, 2, 4, 6}), 3, 1);              // SMT off: the runner's machines
  EXPECT_EQ(slo_cpus(8), (std::vector<int>{0, 2, 4}));
  for (int c : {1, 3, 5, 7}) EXPECT_EQ(bseam_cpu_class(c), (uint32_t)SEAM_CLASS_SIDE) << "offline cpu " << c;
}

TEST_F(Dyn2Bpf, TheKernelSideEnforcesTheFloorEvenIfTheLimitIsLower) {
  bseam_set_maps(1, 3);                            // "This program refuses a limit below the quarter floor."
  bseam_assign_cores();
  EXPECT_EQ(slo_cpus(8), (std::vector<int>{0, 1, 2}));
}

TEST_F(Dyn2Bpf, ALimitAboveTheOnlineCountGivesMemcachedEveryOnlineCpu) {
  bseam_set_maps(50, 2);
  bseam_assign_cores();
  EXPECT_EQ(slo_cpus(8).size(), 8u);
}

TEST_F(Dyn2Bpf, ALimitOfZeroGivesMemcachedNoCores) {
  bseam_set_maps(0, 0);
  bseam_assign_cores();
  EXPECT_TRUE(slo_cpus(8).empty());
}

TEST_F(Dyn2Bpf, OnlyTheCpusThatChangedOwnerArePreempted) {
  std::vector<unsigned> before(8);
  for (unsigned c = 0; c < 8; c++) before[c] = bseam_kicks(c);
  bseam_set_maps(4, 2);                            // 2 -> 4: cpus 2 and 3 flip to memcached
  bseam_assign_cores();
  for (unsigned c = 0; c < 8; c++)
    EXPECT_EQ(bseam_kicks(c) - before[c], (c == 2 || c == 3) ? 1u : 0u) << "cpu " << c;
  for (unsigned c = 0; c < 8; c++) before[c] = bseam_kicks(c);
  bseam_assign_cores();                            // nothing changed: nobody is kicked
  for (unsigned c = 0; c < 8; c++) EXPECT_EQ(bseam_kicks(c), before[c]) << "cpu " << c;
}

TEST_F(Dyn2Bpf, AnOfflineCpuIsRelabelledButNeverKicked) {
  boot(4, cpus({0, 2}), 1, 1);
  unsigned k1 = bseam_kicks(1), k3 = bseam_kicks(3);
  bseam_set_online(cpus({0, 1, 2}));               // cpu 1 comes back: it becomes memcached's second core
  bseam_set_maps(2, 1);
  bseam_assign_cores();
  EXPECT_EQ(slo_cpus(4), (std::vector<int>{0, 1}));
  EXPECT_EQ(bseam_kicks(1) - k1, 1u);
  EXPECT_EQ(bseam_kicks(3), k3) << "offline cpu 3 must not be kicked";
}

// ====================================================================== runnable gauges and renames
TEST_F(Dyn2Bpf, RunnableGaugesFollowWakeupsAndSleeps) {
  task_struct *mc = task("memcached"), *pr = task("pr"), *ssh = task("ssh");
  bseam_runnable(mc); bseam_runnable(pr); bseam_runnable(ssh);
  bseam_runnable(mc);                              // a second runnable without quiescent counts once
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_SLO), 1u);
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_SIDE), 1u);
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_OTHER), 1u);
  bseam_quiescent(pr); bseam_quiescent(pr);        // and a second quiescent removes nothing more
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_SIDE), 0u);
  bseam_quiescent(mc); bseam_quiescent(ssh);
  for (unsigned c : {0u, 1u, 2u}) EXPECT_EQ(bseam_runnable_gauge(c), 0u);
}

// README: "sudo / taskset / stdbuf are other until they exec the real binary; a rename is picked up on
// the next running or stopping."
TEST_F(Dyn2Bpf, AnExecOrRenameIsPickedUpOnTheNextRunningOrStopping) {
  task_struct *p = task("taskset");
  bseam_runnable(p);
  ASSERT_EQ(bseam_runnable_gauge(SEAM_CLASS_OTHER), 1u);
  bseam_rename(p, "memcached");                    // exec
  bseam_running(p);
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_OTHER), 0u);
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_SLO), 1u);
  bseam_rename(p, "mc-worker");                    // still SLO: nothing moves
  bseam_stopping(p, true);
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_SLO), 1u);
  bseam_rename(p, "pr");
  bseam_stopping(p, false);
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_SLO), 0u);
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_SIDE), 1u);
  bseam_quiescent(p);
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_SIDE), 0u) << "the sleep is charged to the class it has now";
}

TEST_F(Dyn2Bpf, ARenameWhileAsleepIsNotCountedTwice) {
  task_struct *p = task("stdbuf");
  bseam_runnable(p);
  bseam_quiescent(p);
  bseam_rename(p, "bfs");
  bseam_stopping(p, false);                        // not counted: only the class is updated
  for (unsigned c : {0u, 1u, 2u}) EXPECT_EQ(bseam_runnable_gauge(c), 0u);
  bseam_runnable(p);
  EXPECT_EQ(bseam_runnable_gauge(SEAM_CLASS_SIDE), 1u);
}

// ====================================================================== wake-up placement (select_cpu)
TEST_F(Dyn2Bpf, AMemcachedWakeupTakesAnIdleMemcachedCoreAndRunsThereDirectly) {
  task_struct *mc = task("memcached", 5);
  bseam_runnable(mc);
  bseam_set_idle(cpus({1, 3, 4}));                 // memcached owns 0,1: only 1 is an idle memcached core
  EXPECT_EQ(bseam_select_cpu(mc, 5), 1);
  EXPECT_FALSE(bseam_idle() >> 1 & 1) << "the idle cpu is claimed so two wakeups cannot both take it";
  auto ins = inserts();
  ASSERT_FALSE(ins.empty());
  EXPECT_EQ(ins.back().dsq, SEAM_DSQ_LOCAL);
  EXPECT_EQ(ins.back().slice, kSlice);
  EXPECT_EQ(local(1), (std::vector<task_struct *>{mc}));
}

TEST_F(Dyn2Bpf, AGapbsWakeupNeverLandsOnAMemcachedCoreEvenIfOnlyThoseAreIdle) {
  task_struct *pr = task("pr", 0);
  bseam_runnable(pr);
  bseam_set_idle(cpus({0, 1}));                    // both idle cores are memcached's
  int32_t cpu = bseam_select_cpu(pr, 0);
  EXPECT_EQ(bseam_cpu_class(cpu), (uint32_t)SEAM_CLASS_SIDE) << "picked cpu " << cpu;
  EXPECT_EQ(bseam_idle(), cpus({0, 1})) << "no memcached core was claimed";
  EXPECT_TRUE(inserts().empty()) << "no direct dispatch: the task goes through enqueue";
}

TEST_F(Dyn2Bpf, AmongItsOwnCoresATaskPrefersThePreviousOne) {
  bseam_set_maps(4, 2);
  bseam_assign_cores();                            // memcached: 0..3
  task_struct *mc = task("memcached", 2);
  bseam_runnable(mc);
  bseam_set_idle(cpus({0, 2, 3}));
  EXPECT_EQ(bseam_select_cpu(mc, 2), 2);
  bseam_set_idle(0);                               // none idle: still its previous memcached core
  EXPECT_EQ(bseam_select_cpu(mc, 3), 3);
}

TEST_F(Dyn2Bpf, AffinityIsRespected) {
  task_struct *mc = task("memcached", 7, cpus({1, 7}));
  bseam_runnable(mc);
  bseam_set_idle(cpus({0, 1}));
  EXPECT_EQ(bseam_select_cpu(mc, 7), 1) << "cpu 0 is idle and memcached's, but not allowed";
}

TEST_F(Dyn2Bpf, WithNoCoreOfItsClassAllowedItFallsBackToThePreviousCpu) {
  task_struct *mc = task("memcached", 6, cpus({5, 6}));   // pinned outside memcached's cores
  bseam_runnable(mc);
  EXPECT_EQ(bseam_select_cpu(mc, 6), 6);
}

TEST_F(Dyn2Bpf, UnclassifiedTasksUseTheKernelsDefaultPicker) {
  task_struct *ssh = task("ssh", 4);
  bseam_runnable(ssh);
  unsigned calls = bseam_select_dfl_calls();
  EXPECT_EQ(bseam_select_cpu(ssh, 4), 4);
  EXPECT_EQ(bseam_select_dfl_calls(), calls + 1);
}

// ====================================================================== enqueue
TEST_F(Dyn2Bpf, WokenTasksGoToTheirClassQueueWithAOneMillisecondSlice) {
  task_struct *mc = task("memcached", 0), *pr = task("pr", 5), *ssh = task("ssh", 5);
  for (task_struct *p : {mc, pr, ssh}) { bseam_runnable(p); bseam_enqueue(p, SEAM_ENQ_WAKEUP); }
  auto ins = inserts();
  ASSERT_EQ(ins.size(), 3u);
  EXPECT_EQ(ins[0].dsq, (uint64_t)SEAM_DSQ_SLO);
  EXPECT_EQ(ins[1].dsq, (uint64_t)SEAM_DSQ_SIDE);
  EXPECT_EQ(ins[2].dsq, (uint64_t)SEAM_DSQ_OTHER);
  for (auto &i : ins) EXPECT_EQ(i.slice, kSlice);
  EXPECT_EQ(bseam_stat(1), 1u);                    // enq_slo
  EXPECT_EQ(bseam_stat(2), 1u);                    // enq_side
  EXPECT_EQ(bseam_stat(0), 1u);                    // enq_other
}

TEST_F(Dyn2Bpf, AGapbsThreadThatUsedUpItsSliceKeepsItsSideCore) {
  task_struct *pr = task("pr", 5);
  bseam_runnable(pr);
  bseam_enqueue(pr, 0);                            // re-enqueue, not a wakeup
  EXPECT_EQ(inserts().back().dsq, SEAM_DSQ_LOCAL);
  EXPECT_EQ(local(5), (std::vector<task_struct *>{pr}));
}

TEST_F(Dyn2Bpf, AGapbsThreadOnAMemcachedCoreIsSentBackToTheSharedSideQueue) {
  task_struct *pr = task("pr", 1);                 // was on cpu 1 when cpu 1 flipped to memcached
  bseam_runnable(pr);
  bseam_enqueue(pr, 0);
  EXPECT_EQ(inserts().back().dsq, (uint64_t)SEAM_DSQ_SIDE);
  EXPECT_TRUE(local(1).empty()) << "it must not stay on memcached's core";
}

TEST_F(Dyn2Bpf, AnIdleSideCoreIsKickedToPullTheSharedSideQueue) {
  task_struct *pr = task("pr", 1);
  bseam_runnable(pr);
  bseam_set_idle(cpus({0, 2, 5}));                 // 0 is memcached; 2 and 5 are side
  unsigned before[8];
  for (unsigned c = 0; c < 8; c++) before[c] = bseam_kicks(c);
  bseam_enqueue(pr, 0);
  EXPECT_EQ(bseam_kicks(2) - before[2], 1u) << "lowest idle side core";
  EXPECT_EQ(bseam_kicks(5), before[5]);
  EXPECT_EQ(bseam_kicks(0), before[0]) << "an idle memcached core is not woken for GAPBS";
  EXPECT_EQ(bseam_idle() & (1ULL << 2), 0u) << "claimed, so the next task wakes another core";
}

TEST_F(Dyn2Bpf, AGapbsThreadThatKeepsItsCoreDoesNotWakeAnother) {
  task_struct *pr = task("pr", 5);
  bseam_runnable(pr);
  bseam_set_idle(cpus({2, 3}));
  unsigned before[8];
  for (unsigned c = 0; c < 8; c++) before[c] = bseam_kicks(c);
  bseam_enqueue(pr, 0);
  EXPECT_EQ(inserts().back().dsq, SEAM_DSQ_LOCAL);
  for (unsigned c = 0; c < 8; c++) EXPECT_EQ(bseam_kicks(c), before[c]) << "cpu " << c;
}

TEST_F(Dyn2Bpf, APinnedTaskOnAMemcachedCoreRunsOnItsNextSlice) {
  task_struct *kw = task("kworker/1:0", 1, cpus({1}));
  bseam_runnable(kw);
  bseam_enqueue(kw, SEAM_ENQ_WAKEUP);
  EXPECT_EQ(inserts().back().dsq, SEAM_DSQ_LOCAL_ON | 1);
  EXPECT_EQ(local(1), (std::vector<task_struct *>{kw}));
}

TEST_F(Dyn2Bpf, APinnedTaskOnASideCoreWaitsInThatCoresBatch) {
  task_struct *kw = task("ksoftirqd/5", 5, cpus({5}));
  bseam_runnable(kw);
  bseam_enqueue(kw, SEAM_ENQ_WAKEUP);
  EXPECT_EQ(inserts().back().dsq, SEAM_DSQ_KTHREAD(5));
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_KTHREAD(5)), 1u);
}

TEST_F(Dyn2Bpf, WithBatchingOffAPinnedTaskOnASideCoreRunsOnItsNextSlice) {
  task_struct *kw = task("ksoftirqd/5", 5, cpus({5})), *pr = task("pr", 5);
  bseam_set_batch(0, kBatch);
  bseam_runnable(kw);
  bseam_enqueue(kw, SEAM_ENQ_WAKEUP);
  EXPECT_EQ(inserts().back().dsq, SEAM_DSQ_LOCAL_ON | 5);
  EXPECT_EQ(local(5), (std::vector<task_struct *>{kw}));
  bseam_runnable(pr);
  bseam_set_now(10 * kBatch);
  bseam_enqueue(pr, 0);
  EXPECT_EQ(inserts().back().dsq, SEAM_DSQ_LOCAL);
}

// Every KTHREAD_BATCH_NS the GAPBS thread on a side core gives its core up once, so the batch can run.
TEST_F(Dyn2Bpf, ASideCoreHandsItsBatchedKthreadsTheCoreEveryTwoHundredMilliseconds) {
  task_struct *pr = task("pr", 5), *kw = task("ksoftirqd/5", 5, cpus({5}));
  bseam_runnable(pr); bseam_runnable(kw);
  bseam_enqueue(kw, SEAM_ENQ_WAKEUP);              // one pinned kthread is waiting on cpu 5
  auto where = [&](uint64_t now) { bseam_set_now(now); bseam_enqueue(pr, 0); return inserts().back().dsq; };
  EXPECT_EQ(where(1 * kMs), (uint64_t)SEAM_DSQ_SIDE) << "first time: the batch is due at once";
  EXPECT_EQ(where(2 * kMs), SEAM_DSQ_LOCAL) << "then the GAPBS thread keeps its core ...";
  EXPECT_EQ(where(1 * kMs + kBatch - 1), SEAM_DSQ_LOCAL) << "... for a whole batch period";
  EXPECT_EQ(where(1 * kMs + kBatch), (uint64_t)SEAM_DSQ_SIDE) << "and gives it up once per period";
  EXPECT_EQ(where(2 * kMs + kBatch), SEAM_DSQ_LOCAL);
}

TEST_F(Dyn2Bpf, WithoutWaitingKthreadsTheSideCoreIsNeverGivenUp) {
  task_struct *pr = task("pr", 5);
  bseam_runnable(pr);
  for (uint64_t t = 1; t < 10; t++) {
    bseam_set_now(t * kBatch);
    bseam_enqueue(pr, 0);
    EXPECT_EQ(inserts().back().dsq, SEAM_DSQ_LOCAL) << "t=" << t;
  }
}

// ====================================================================== dispatch: the isolation itself
TEST_F(Dyn2Bpf, AMemcachedCoreNeverPullsGapbsEvenWhenItHasNothingElse) {
  task_struct *pr = task("pr");
  bseam_dsq_push(SEAM_DSQ_SIDE, pr);
  bseam_dispatch(0);
  EXPECT_TRUE(local(0).empty());
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_SIDE), 1u) << "GAPBS stays queued for a side core";
}

TEST_F(Dyn2Bpf, AGapbsCoreNeverPullsMemcachedEvenWhenItHasNothingElse) {
  task_struct *mc = task("memcached");
  bseam_dsq_push(SEAM_DSQ_SLO, mc);
  bseam_dispatch(5);
  EXPECT_TRUE(local(5).empty());
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_SLO), 1u);
}

TEST_F(Dyn2Bpf, EachCoreServesItsOwnClassFirstThenUnclassifiedTasks) {
  task_struct *mc = task("memcached"), *pr = task("pr"), *ssh = task("ssh"), *perf = task("perf");
  bseam_dsq_push(SEAM_DSQ_OTHER, ssh); bseam_dsq_push(SEAM_DSQ_OTHER, perf);
  bseam_dsq_push(SEAM_DSQ_SLO, mc); bseam_dsq_push(SEAM_DSQ_SIDE, pr);
  bseam_dispatch(0);
  EXPECT_EQ(local(0), (std::vector<task_struct *>{mc})) << "own class before unclassified";
  bseam_dispatch(1);
  EXPECT_EQ(local(1), (std::vector<task_struct *>{ssh})) << "own queue empty: an unclassified task";
  bseam_dispatch(5);
  EXPECT_EQ(local(5), (std::vector<task_struct *>{pr}));
  bseam_dispatch(6);
  EXPECT_EQ(local(6), (std::vector<task_struct *>{perf}));
}

TEST_F(Dyn2Bpf, ASideCoreRunsItsDueKthreadBatchBeforeGapbs) {
  std::vector<task_struct *> kws;
  for (int i = 0; i < 10; i++) { kws.push_back(task("kworker/5:0", 5, cpus({5}))); bseam_dsq_push(SEAM_DSQ_KTHREAD(5), kws.back()); }
  task_struct *pr = task("pr");
  bseam_dsq_push(SEAM_DSQ_SIDE, pr);
  bseam_dispatch(5);
  auto l = local(5);
  ASSERT_EQ(l.size(), 9u) << "at most 8 kthreads per dispatch, then one GAPBS thread";
  for (int i = 0; i < 8; i++) EXPECT_EQ(l[i], kws[i]);
  EXPECT_EQ(l[8], pr);
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_KTHREAD(5)), 2u);
}

TEST_F(Dyn2Bpf, BatchCountersCountEachYieldAndEachKthreadThatRuns) {
  task_struct *kw = task("ksoftirqd/5", 5, cpus({5}));
  task_struct *mc_kw = task("kworker/1:0", 1, cpus({1}));
  bseam_runnable(kw);
  bseam_enqueue(kw, SEAM_ENQ_WAKEUP);
  EXPECT_EQ(bseam_stat(4), 0u) << "queued, but the core has not switched to it yet";
  EXPECT_EQ(bseam_stat(5), 0u);
  bseam_dispatch(5);
  EXPECT_EQ(bseam_stat(4), 1u) << "this dispatch ran the batch";
  EXPECT_EQ(bseam_stat(5), 1u);
  bseam_dispatch(5);
  EXPECT_EQ(bseam_stat(4), 1u) << "an empty batch is not another switch";
  EXPECT_EQ(bseam_stat(5), 1u);
  bseam_runnable(mc_kw);
  bseam_enqueue(mc_kw, SEAM_ENQ_WAKEUP);
  bseam_dispatch(1);
  EXPECT_EQ(bseam_stat(4), 1u);
  EXPECT_EQ(bseam_stat(5), 1u) << "a memcached core does not batch";
}

TEST_F(Dyn2Bpf, ASideCoreHoldsTheBatchUntilThePeriodElapses) {
  task_struct *first = task("ksoftirqd/5", 5, cpus({5}));
  task_struct *second = task("kworker/5:1", 5, cpus({5}));
  bseam_runnable(first);
  bseam_enqueue(first, SEAM_ENQ_WAKEUP);
  bseam_set_now(1 * kMs);
  bseam_dispatch(5);
  EXPECT_EQ(bseam_stat(4), 1u);
  EXPECT_EQ(bseam_stat(5), 1u);
  bseam_set_now(2 * kMs);
  bseam_runnable(second);
  bseam_enqueue(second, SEAM_ENQ_WAKEUP);
  bseam_dispatch(5);
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_KTHREAD(5)), 1u) << "still inside 200 ms";
  EXPECT_EQ(bseam_stat(4), 1u);
  EXPECT_EQ(bseam_stat(5), 1u);
  bseam_set_now(1 * kMs + kBatch);
  bseam_dispatch(5);
  EXPECT_EQ(bseam_stat(4), 2u);
  EXPECT_EQ(bseam_stat(5), 2u);
}

TEST_F(Dyn2Bpf, WithBatchingOffEachSideCoreJobIsItsOwnSwitch) {
  task_struct *kw = task("ksoftirqd/5", 5, cpus({5}));
  task_struct *mc_kw = task("kworker/1:0", 1, cpus({1}));
  bseam_set_batch(0, kBatch);
  bseam_runnable(kw);
  bseam_enqueue(kw, SEAM_ENQ_WAKEUP);
  bseam_enqueue(kw, SEAM_ENQ_WAKEUP);
  EXPECT_EQ(bseam_stat(4), 2u);
  EXPECT_EQ(bseam_stat(5), 2u);
  bseam_runnable(mc_kw);
  bseam_enqueue(mc_kw, SEAM_ENQ_WAKEUP);
  EXPECT_EQ(bseam_stat(4), 2u) << "a memcached core is not part of this count";
  EXPECT_EQ(bseam_stat(5), 2u);
}

TEST_F(Dyn2Bpf, AKthreadBatchIsOnlyEverRunByItsOwnCpu) {
  task_struct *kw = task("kworker/5:0", 5, cpus({5}));
  bseam_dsq_push(SEAM_DSQ_KTHREAD(5), kw);
  for (int c : {0, 1, 2, 3, 4, 6, 7}) { bseam_dispatch(c); EXPECT_TRUE(local(c).empty()) << "cpu " << c; }
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_KTHREAD(5)), 1u);
}

// A randomized end-to-end run of wakeup -> select_cpu -> enqueue -> dispatch while the split moves. After
// every step, each task that arrived on a CPU's local queue must be compatible with that CPU at that
// moment: memcached never on a side core, GAPBS never on a memcached core. (Pinned tasks are excluded by
// construction: every task here may run anywhere. A core that changes owner later is kicked, so only the
// moment of arrival matters.)
TEST_F(Dyn2Bpf, PropertyMemcachedAndGapbsNeverArriveOnTheOtherClassesCore) {
  std::mt19937 rng(11);
  std::vector<task_struct *> pool;
  const char *names[] = {"memcached", "mc-worker", "pr", "bfs", "cc_sv", "ssh", "perf"};
  for (int i = 0; i < 60; i++) pool.push_back(task(names[rng() % 7], (int32_t)(rng() % 8)));
  for (task_struct *p : pool) bseam_runnable(p);
  unsigned arrivals = 0;
  for (int step = 0; step < 5000; step++) {
    bseam_clear_locals_and_log();
    std::vector<uint32_t> owner(8);
    task_struct *p = pool[rng() % pool.size()];
    const unsigned action = rng() % 6;
    const char *what[] = {"split moved", "wakeup", "re-enqueue", "dispatch", "running", "clock"};
    switch (action) {
      case 0: bseam_set_maps(2 + rng() % 7, 2); bseam_assign_cores(); break;   // the loader moves the split
      case 1: {                                                                 // a wakeup
        bseam_quiescent(p);
        bseam_runnable(p);
        bseam_set_idle(rng() & 0xff);
        for (unsigned c = 0; c < 8; c++) owner[c] = bseam_cpu_class(c);
        int32_t cpu = bseam_select_cpu(p, p->cpu);
        if (cpu >= 0 && cpu < 8) p->cpu = cpu;
        if (inserts().empty()) bseam_enqueue(p, SEAM_ENQ_WAKEUP);
        break;
      }
      case 2: bseam_enqueue(p, 0); break;                                       // slice expired
      case 3: {                                                                 // a core looks for work
        for (task_struct *q : pool)                                             // the queue its class uses
          if (rng() % 8 == 0) bseam_dsq_push(bseam_classify(q) == SEAM_CLASS_SLO ? SEAM_DSQ_SLO
                                             : bseam_classify(q) == SEAM_CLASS_SIDE ? SEAM_DSQ_SIDE : SEAM_DSQ_OTHER, q);
        bseam_dispatch((int32_t)(rng() % 8));
        break;
      }
      case 4: bseam_running(p); break;
      default: bseam_set_now((uint64_t)step * kMs); break;
    }
    for (unsigned c = 0; c < 8; c++) {
      uint32_t cls_cpu = bseam_cpu_class(c);
      for (task_struct *t : local(c)) {
        uint32_t cls_task = bseam_classify(t);
        arrivals++;
        ASSERT_FALSE(cls_task == SEAM_CLASS_SLO && cls_cpu == SEAM_CLASS_SIDE)
            << "step " << step << " (" << what[action] << "): memcached task '" << t->comm << "' (task cpu "
            << t->cpu << ") placed on side core " << c;
        ASSERT_FALSE(cls_task == SEAM_CLASS_SIDE && cls_cpu == SEAM_CLASS_SLO)
            << "step " << step << " (" << what[action] << "): GAPBS task '" << t->comm << "' (task cpu "
            << t->cpu << ") placed on memcached core " << c;
      }
    }
  }
  EXPECT_GT(arrivals, 500u) << "the run must actually place tasks for the check to mean anything";
}