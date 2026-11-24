// Step 4 in the kernel: idle memcached cores are lent to the side load with a short slice, and taken back
// when memcached needs them. Memcached still never runs on a side core.
// Default machine: 8 CPUs, memcached owns 0 and 1, the side load 2..7, borrowing on, 200 us borrow slice.
#include <random>
#include "dyn2_bpf_fixture.h"

using namespace dyn2test;

class Dyn2Borrow : public Dyn2Kernel {
 protected:
  void make_pressure() {   // one period in which memcached queued: lending stops
    task_struct *mc = task("memcached");
    wake_run_sleep(mc, 0, 3 * kMs, 1 * kUs);
    period();
    ASSERT_EQ(bseam_lend_ok(), 0u);
  }
};

// ---------------------------------------------------------------------- lend
TEST_F(Dyn2Borrow, AnIdleMemcachedCoreBorrowsASideTaskWhenItHasNothingElse) {
  task_struct *pr = task("pr", 3);
  bseam_dsq_push(SEAM_DSQ_SIDE, pr);
  bseam_dispatch(0);
  EXPECT_EQ(local(0), (std::vector<task_struct *>{pr}));
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_SIDE), 0u);
}

TEST_F(Dyn2Borrow, MemcachedsOwnQueueComesFirst) {
  task_struct *mc = task("memcached"), *pr = task("pr", 3);
  bseam_dsq_push(SEAM_DSQ_SLO, mc);
  bseam_dsq_push(SEAM_DSQ_SIDE, pr);
  bseam_dispatch(0);
  EXPECT_EQ(local(0), (std::vector<task_struct *>{mc}));
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_SIDE), 1u) << "nothing borrowed while memcached has work";
}

TEST_F(Dyn2Borrow, UnclassifiedTasksComeBeforeBorrowing) {
  task_struct *ssh = task("ssh"), *pr = task("pr", 3);
  bseam_dsq_push(SEAM_DSQ_OTHER, ssh);
  bseam_dsq_push(SEAM_DSQ_SIDE, pr);
  bseam_dispatch(0);
  EXPECT_EQ(local(0), (std::vector<task_struct *>{ssh}));
}

TEST_F(Dyn2Borrow, NothingIsLentUnderPressure) {
  make_pressure();
  task_struct *pr = task("pr", 3);
  bseam_dsq_push(SEAM_DSQ_SIDE, pr);
  bseam_dispatch(0);
  EXPECT_TRUE(local(0).empty());
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_SIDE), 1u);
}

TEST_F(Dyn2Borrow, ASideCoreStillNeverRunsMemcached) {
  task_struct *mc = task("memcached");
  bseam_dsq_push(SEAM_DSQ_SLO, mc);
  bseam_dispatch(5);
  EXPECT_TRUE(local(5).empty());
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_SLO), 1u);
}

// ---------------------------------------------------------------------- the borrower
TEST_F(Dyn2Borrow, ABorrowerGetsTheShortSliceAndIsCounted) {
  task_struct *pr = task("pr", 0);
  bseam_running(pr);
  EXPECT_EQ(pr->scx.slice, kBorrowSlice);
  EXPECT_EQ(bseam_stat(SEAM_STAT_BORROW), 1u);
  EXPECT_EQ(bseam_cpu_running(0), (uint32_t)SEAM_CLASS_SIDE);
}

TEST_F(Dyn2Borrow, ASideTaskOnItsOwnCoreKeepsItsSlice) {
  task_struct *pr = task("pr", 4);
  bseam_running(pr);
  EXPECT_EQ(pr->scx.slice, kSlice);
  EXPECT_EQ(bseam_stat(SEAM_STAT_BORROW), 0u);
  EXPECT_EQ(bseam_cpu_running(4), (uint32_t)SEAM_CLASS_SIDE);
}

TEST_F(Dyn2Borrow, AShorterSliceThanTheBorrowSliceIsKept) {
  task_struct *pr = task("pr", 0);
  pr->scx.slice = 50 * kUs;
  bseam_running(pr);
  EXPECT_EQ(pr->scx.slice, 50 * kUs);
}

TEST_F(Dyn2Borrow, StoppingMarksTheCpuIdle) {
  task_struct *pr = task("pr", 0);
  bseam_running(pr);
  bseam_stopping(pr, true);
  EXPECT_EQ(bseam_cpu_running(0), (uint32_t)SEAM_RUN_IDLE);
}

TEST_F(Dyn2Borrow, APreemptedBorrowerGoesBackToTheSharedSideQueue) {
  task_struct *pr = task("pr", 0);
  enqueue(pr, 0);                      // slice over / preempted on memcached core 0
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_SIDE), 1u);
  EXPECT_TRUE(local(0).empty());
}

// ---------------------------------------------------------------------- wake an idle memcached core
TEST_F(Dyn2Borrow, AQueuedSideTaskWakesAnIdleMemcachedCoreWhenNoSideCoreIsIdle) {
  bseam_set_idle(cpus({1}));
  task_struct *pr = task("pr", 3);
  enqueue(pr, kWakeup);
  EXPECT_EQ(bseam_kicks(1), 1u);
  EXPECT_EQ(bseam_preempt_kicks(1), 0u) << "an idle kick, not a preemption";
  EXPECT_EQ(bseam_idle() & cpus({1}), 0u) << "claimed, so the next task wakes another core";
}

TEST_F(Dyn2Borrow, AnIdleSideCoreIsPreferredOverLending) {
  bseam_set_idle(cpus({0, 1, 6}));
  task_struct *pr = task("pr", 3);
  enqueue(pr, kWakeup);
  EXPECT_EQ(bseam_kicks(6), 1u);
  EXPECT_EQ(bseam_kicks(0) + bseam_kicks(1), 0u);
}

TEST_F(Dyn2Borrow, NoMemcachedCoreIsWokenForTheSideLoadUnderPressure) {
  make_pressure();
  bseam_set_idle(cpus({1}));
  unsigned k = bseam_kicks(1);
  task_struct *pr = task("pr", 3);
  enqueue(pr, kWakeup);
  EXPECT_EQ(bseam_kicks(1), k);
}

// ---------------------------------------------------------------------- reclaim
TEST_F(Dyn2Borrow, AWakingMemcachedTaskPreemptsABorrower) {
  bseam_set_running(1, SEAM_CLASS_SIDE);        // a GAPBS thread borrowed core 1
  task_struct *mc = task("memcached", 0);
  enqueue(mc, kWakeup);
  EXPECT_EQ(bseam_dsq_len(SEAM_DSQ_SLO), 1u);
  EXPECT_EQ(bseam_preempt_kicks(1), 1u);
  EXPECT_EQ(bseam_cpu_running(1), (uint32_t)SEAM_RUN_LEAVING);
  EXPECT_EQ(bseam_stat(SEAM_STAT_PREEMPT), 1u);
}

TEST_F(Dyn2Borrow, TwoWakeupsPreemptTwoDifferentBorrowers) {
  bseam_set_running(0, SEAM_CLASS_SIDE);
  bseam_set_running(1, SEAM_CLASS_SIDE);
  task_struct *a = task("mc-worker", 0), *b = task("mc-worker", 1);
  enqueue(a, kWakeup);
  enqueue(b, kWakeup);
  EXPECT_EQ(bseam_preempt_kicks(0), 1u);
  EXPECT_EQ(bseam_preempt_kicks(1), 1u);
}

TEST_F(Dyn2Borrow, AnIdleMemcachedCoreIsWokenBeforeAnyBorrowerIsPreempted) {
  bseam_set_idle(cpus({0}));
  bseam_set_running(1, SEAM_CLASS_SIDE);
  task_struct *mc = task("memcached", 1);
  enqueue(mc, kWakeup);
  EXPECT_EQ(bseam_kicks(0), 1u);
  EXPECT_EQ(bseam_preempt_kicks(1), 0u);
}

TEST_F(Dyn2Borrow, ASliceEndingOnItsOwnMemcachedCoreDoesNotPreemptABorrower) {
  bseam_set_running(1, SEAM_CLASS_SIDE);
  task_struct *mc = task("memcached", 0);
  enqueue(mc, 0);                      // not a wake-up, and cpu 0 is memcached's
  EXPECT_EQ(bseam_preempt_kicks(1), 0u);
}

TEST_F(Dyn2Borrow, AMemcachedTaskPushedOffAFormerMemcachedCoreReclaimsOne) {
  bseam_set_running(1, SEAM_CLASS_SIDE);
  task_struct *mc = task("memcached", 5);       // core 5 stopped being memcached's
  enqueue(mc, 0);
  EXPECT_EQ(bseam_preempt_kicks(1), 1u);
}

TEST_F(Dyn2Borrow, ASideTaskOnASideCoreIsNeverPreemptedForMemcached) {
  for (unsigned c = 2; c < 8; c++) bseam_set_running(c, SEAM_CLASS_SIDE);
  task_struct *mc = task("memcached", 0);
  enqueue(mc, kWakeup);
  for (unsigned c = 2; c < 8; c++) EXPECT_EQ(bseam_preempt_kicks(c), 0u) << "cpu " << c;
}

TEST_F(Dyn2Borrow, MemcachedNeverPreemptsMemcached) {
  bseam_set_running(0, SEAM_CLASS_SLO);
  bseam_set_running(1, SEAM_CLASS_SLO);
  task_struct *mc = task("memcached", 0);
  enqueue(mc, kWakeup);
  EXPECT_EQ(bseam_preempt_kicks(0) + bseam_preempt_kicks(1), 0u);
}

TEST_F(Dyn2Borrow, ABorrowerAlreadyLeavingIsNotKickedTwice) {
  bseam_set_running(1, SEAM_RUN_LEAVING);
  task_struct *mc = task("memcached", 0);
  enqueue(mc, kWakeup);
  EXPECT_EQ(bseam_preempt_kicks(1), 0u);
}

// ---------------------------------------------------------------------- off
class Dyn2BorrowOff : public Dyn2Kernel {
 protected:
  void SetUp() override { boot(8, first(8), 2, 8, 0); }
};

TEST_F(Dyn2BorrowOff, AMemcachedCoreNeverPullsTheSideLoad) {
  task_struct *pr = task("pr", 3);
  bseam_dsq_push(SEAM_DSQ_SIDE, pr);
  bseam_dispatch(0);
  EXPECT_TRUE(local(0).empty());
  EXPECT_EQ(bseam_lend_ok(), 0u);
}

TEST_F(Dyn2BorrowOff, NoMemcachedCoreIsWokenForTheSideLoad) {
  bseam_set_idle(cpus({1}));
  task_struct *pr = task("pr", 3);
  enqueue(pr, kWakeup);
  EXPECT_EQ(bseam_kicks(1), 0u);
}

TEST_F(Dyn2BorrowOff, NothingIsPreemptedForMemcached) {
  bseam_set_running(1, SEAM_CLASS_SIDE);
  task_struct *mc = task("memcached", 0);
  enqueue(mc, kWakeup);
  EXPECT_EQ(bseam_preempt_kicks(1), 0u);
}

TEST_F(Dyn2BorrowOff, AnIdleMemcachedCoreIsStillWokenForQueuedMemcached) {
  bseam_set_idle(cpus({1}));
  task_struct *mc = task("memcached", 0);
  enqueue(mc, kWakeup);
  EXPECT_EQ(bseam_kicks(1), 1u);
}

// ---------------------------------------------------------------------- property
// Random wake-ups, dispatches, runs and controller periods with borrowing on. Whatever happens:
// memcached is never put on a side core; a side task reaches a memcached core only through dispatch
// while lending is allowed; and a preemption only ever hits a memcached core running a borrower.
class Dyn2BorrowProperty : public Dyn2Kernel, public ::testing::WithParamInterface<unsigned> {};
TEST_P(Dyn2BorrowProperty, MemcachedStaysOnItsCoresAndOnlyBorrowersArePreempted) {
  std::mt19937 rng(GetParam());
  std::vector<task_struct *> mcs, side;
  for (int i = 0; i < 4; i++) mcs.push_back(task("mc-worker", i % 2));
  for (int i = 0; i < 8; i++) side.push_back(task("pr", 2 + i % 6));

  for (int step = 0; step < 3000; step++) {
    std::vector<uint32_t> running(8), klass(8);
    std::vector<unsigned> pk(8);
    for (unsigned c = 0; c < 8; c++) { running[c] = bseam_cpu_running(c); klass[c] = bseam_cpu_class(c); pk[c] = bseam_preempt_kicks(c); }
    uint32_t lend_before = bseam_lend_ok();
    bseam_clear_locals_and_log();
    bseam_set_idle(rng() & 0xff);
    int32_t cpu = (int32_t)(rng() % 8);
    switch (rng() % 7) {
      case 0: { task_struct *m = mcs[rng() % mcs.size()]; m->cpu = cpu; enqueue(m, kWakeup); break; }
      case 1: { task_struct *s = side[rng() % side.size()]; s->cpu = cpu; enqueue(s, kWakeup); break; }
      case 2: bseam_dispatch(cpu); break;
      case 3: { task_struct *s = side[rng() % side.size()]; s->cpu = cpu; bseam_running(s); advance(rng() % (300 * kUs)); bseam_stopping(s, rng() % 2); break; }
      case 4: { task_struct *m = mcs[rng() % mcs.size()]; if (klass[cpu] == SEAM_CLASS_SLO) { m->cpu = cpu; bseam_running(m); advance(rng() % (300 * kUs)); bseam_stopping(m, rng() % 2); } break; }
      case 5: advance(rng() % (2 * kMs)); period(); break;
      case 6: bseam_set_guard(rng() % 1500, 1000); break;
    }
    for (unsigned c = 0; c < 8; c++) {
      for (task_struct *t : local(c)) {
        bool is_mc = std::find(mcs.begin(), mcs.end(), t) != mcs.end();
        if (is_mc) {
          ASSERT_EQ(bseam_cpu_class(c), (uint32_t)SEAM_CLASS_SLO) << "memcached on side core " << c << " step " << step;
        }
        if (!is_mc && klass[c] == SEAM_CLASS_SLO && bseam_cpu_class(c) == SEAM_CLASS_SLO) {
          ASSERT_TRUE(lend_before) << "side task lent while lending was off, cpu " << c << " step " << step;
        }
      }
      if (bseam_preempt_kicks(c) > pk[c] && klass[c] == bseam_cpu_class(c)) {
        // not a relabel by the controller: it must be a reclaim of a borrower
        ASSERT_EQ(klass[c], (uint32_t)SEAM_CLASS_SLO) << "preempted a side core " << c << " step " << step;
        ASSERT_EQ(running[c], (uint32_t)SEAM_CLASS_SIDE) << "preempted a non-borrower on " << c << " step " << step;
      }
    }
  }
}
INSTANTIATE_TEST_SUITE_P(Seeds, Dyn2BorrowProperty, ::testing::Values(1u, 2u, 3u, 4u, 5u));