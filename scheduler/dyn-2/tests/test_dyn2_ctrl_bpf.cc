// Step 3 in the kernel: the bpf_timer, the signal measured on memcached tasks, and the core count the
// controller writes and applies. The decision rules themselves are in test_controller.cc; these tests
// check that scx_dyn2.bpf.c feeds them the right numbers and acts on the answer.
#include "dyn2_bpf_fixture.h"

using namespace dyn2test;

class Dyn2Ctrl : public Dyn2Kernel {};

// ---------------------------------------------------------------------- the timer
TEST_F(Dyn2Ctrl, AttachStartsTheTimerOncePerPeriod) {
  EXPECT_EQ(bseam_timer_starts(), 1u);
  EXPECT_EQ(bseam_timer_period(), kPeriod);
}

TEST_F(Dyn2Ctrl, EachFireRunsOnePeriodAndRearmsTheTimer) {
  period();
  period();
  uint64_t delay, periods; uint32_t util, lend;
  bseam_report(&delay, &util, &lend, &periods);
  EXPECT_EQ(periods, 2u);
  EXPECT_EQ(bseam_timer_starts(), 3u);
}

class Dyn2CtrlFastPeriod : public Dyn2Kernel {
  void configure() override { bseam_set_ctrl(500 * kUs, 0, 0, 0, 0, 0); }
};
TEST_F(Dyn2CtrlFastPeriod, TheConfiguredPeriodIsUsed) { EXPECT_EQ(bseam_timer_period(), 500 * kUs); }

class Dyn2CtrlTooFast : public Dyn2Kernel {
  void configure() override { bseam_set_ctrl(1 * kUs, 0, 0, 0, 0, 0); }
};
TEST_F(Dyn2CtrlTooFast, APeriodBelowOneHundredMicrosecondsIsRaised) {
  EXPECT_EQ(bseam_timer_period(), 100 * kUs);
}

// ---------------------------------------------------------------------- start
TEST_F(Dyn2Ctrl, MemcachedStartsAtTheFloor) {
  EXPECT_EQ(bseam_limit(), 2u);
  EXPECT_EQ(slo_cpus(8), (std::vector<int>{0, 1}));
}

TEST_F(Dyn2Ctrl, LendingStartsAllowedWhenBorrowingIsOn) { EXPECT_EQ(bseam_lend_ok(), 1u); }

// ---------------------------------------------------------------------- the signal
TEST_F(Dyn2Ctrl, QueueingIsMeasuredFromWakeupToRunning) {
  task_struct *mc = task("memcached");
  wake_run_sleep(mc, 0, 30 * kUs, 10 * kUs);
  wake_run_sleep(mc, 1, 10 * kUs, 10 * kUs);
  period();
  uint64_t delay, periods; uint32_t util, lend;
  bseam_report(&delay, &util, &lend, &periods);
  EXPECT_EQ(delay, 20 * kUs) << "mean of 30 us and 10 us";
}

TEST_F(Dyn2Ctrl, UtilisationIsMemcachedBusyTimeOverItsCores) {
  task_struct *a = task("mc-worker"), *b = task("mc-worker");
  wake_run_sleep(a, 0, 0, 500 * kUs);
  wake_run_sleep(b, 1, 0, 300 * kUs);
  period();
  uint64_t delay, periods; uint32_t util, lend;
  bseam_report(&delay, &util, &lend, &periods);
  EXPECT_EQ(util, 40u) << "800 us of work on 2 cores in 1 ms";
}

TEST_F(Dyn2Ctrl, SideAndUnclassifiedTasksAreNotMeasured) {
  task_struct *pr = task("pr"), *ssh = task("ssh");
  wake_run_sleep(pr, 3, 900 * kUs, 900 * kUs);
  wake_run_sleep(ssh, 0, 900 * kUs, 900 * kUs);
  EXPECT_EQ(period(), 2u);
  uint64_t delay, periods; uint32_t util, lend;
  bseam_report(&delay, &util, &lend, &periods);
  EXPECT_EQ(delay, 0u);
  EXPECT_EQ(util, 0u);
}

TEST_F(Dyn2Ctrl, APreemptedMemcachedTaskWaitsAgainUntilItRunsNext) {
  task_struct *mc = task("memcached");
  bseam_runnable(mc);
  mc->cpu = 0;
  bseam_running(mc);              // no wait
  advance(100 * kUs);
  bseam_stopping(mc, true);       // preempted, still runnable
  advance(60 * kUs);
  bseam_running(mc);              // waited 60 us
  bseam_stopping(mc, false);
  bseam_quiescent(mc);
  period();
  uint64_t delay, periods; uint32_t util, lend;
  bseam_report(&delay, &util, &lend, &periods);
  EXPECT_EQ(delay, 30 * kUs) << "two waits: 0 and 60 us";
}

TEST_F(Dyn2Ctrl, ATaskThatBlocksBeforeRunningIsNotAWait) {
  task_struct *mc = task("memcached");
  bseam_runnable(mc);
  advance(500 * kUs);
  bseam_quiescent(mc);            // went back to sleep without a CPU (dequeued)
  advance(500 * kUs);
  bseam_runnable(mc);
  advance(5 * kUs);
  mc->cpu = 0;
  bseam_running(mc);
  period();
  uint64_t delay, periods; uint32_t util, lend;
  bseam_report(&delay, &util, &lend, &periods);
  EXPECT_EQ(delay, 5 * kUs);
}

TEST_F(Dyn2Ctrl, EachPeriodStartsWithAnEmptyWindow) {
  task_struct *mc = task("memcached");
  wake_run_sleep(mc, 0, 40 * kUs, 10 * kUs);
  period();
  period();
  uint64_t delay, periods; uint32_t util, lend;
  bseam_report(&delay, &util, &lend, &periods);
  EXPECT_EQ(delay, 0u);
  EXPECT_EQ(util, 0u);
}

TEST_F(Dyn2Ctrl, AMemcachedRenameIsMeasuredFromTheNextWakeup) {
  task_struct *t = task("memcached");
  bseam_rename(t, "mc-worker");   // memcached's workers rename themselves
  wake_run_sleep(t, 0, 25 * kUs, 1 * kUs);
  period();
  uint64_t delay, periods; uint32_t util, lend;
  bseam_report(&delay, &util, &lend, &periods);
  EXPECT_EQ(delay, 25 * kUs);
}

// ---------------------------------------------------------------------- the decision, applied
TEST_F(Dyn2Ctrl, QueueingGrowsTheCoreSetInTheSamePeriod) {
  task_struct *mc = task("memcached");
  std::vector<unsigned> before(8);
  for (unsigned c = 0; c < 8; c++) before[c] = bseam_preempt_kicks(c);
  wake_run_sleep(mc, 0, 150 * kUs, 10 * kUs);   // 3 x the 50 us threshold
  EXPECT_EQ(period(), 5u);
  EXPECT_EQ(slo_cpus(8), (std::vector<int>{0, 1, 2, 3, 4}));
  for (unsigned c = 0; c < 8; c++)
    EXPECT_EQ(bseam_preempt_kicks(c) - before[c], (c >= 2 && c <= 4) ? 1u : 0u) << "cpu " << c;
}

TEST_F(Dyn2Ctrl, BusyMemcachedCoresGrowByOne) {
  task_struct *a = task("mc-worker"), *b = task("mc-worker");
  wake_run_sleep(a, 0, 0, 850 * kUs);
  wake_run_sleep(b, 1, 0, 850 * kUs);   // 85 % of 2 cores
  EXPECT_EQ(period(), 3u);
}

TEST_F(Dyn2Ctrl, ShortWaitsOnIdleCoresChangeNothing) {
  task_struct *mc = task("memcached");
  for (int i = 0; i < 20; i++) {
    wake_run_sleep(mc, 0, 20 * kUs, 50 * kUs);   // between the thresholds
    EXPECT_EQ(period(), 2u);
  }
}

TEST_F(Dyn2Ctrl, CalmPeriodsGiveCoresBackOneAtATime) {
  task_struct *mc = task("memcached");
  wake_run_sleep(mc, 0, 150 * kUs, 10 * kUs);
  ASSERT_EQ(period(), 5u);
  for (int i = 0; i < 49; i++) EXPECT_EQ(period(), 5u) << "calm period " << i;
  EXPECT_EQ(period(), 4u);
  EXPECT_EQ(slo_cpus(8), (std::vector<int>{0, 1, 2, 3}));
  for (int i = 0; i < 49; i++) EXPECT_EQ(period(), 4u);
  EXPECT_EQ(period(), 3u);
}

TEST_F(Dyn2Ctrl, NeverBelowTheFloor) {
  for (int i = 0; i < 500; i++) ASSERT_EQ(period(), 2u);
}

TEST_F(Dyn2Ctrl, TheSafetyNetTakesEveryCoreWhenP99ReachesTheSlo) {
  bseam_set_guard(1200, 1000);
  EXPECT_EQ(period(), 8u);
  EXPECT_EQ(slo_cpus(8).size(), 8u);
}

TEST_F(Dyn2Ctrl, TheSafetyNetBlocksGivingCoresBackNearTheSlo) {
  task_struct *mc = task("memcached");
  wake_run_sleep(mc, 0, 150 * kUs, 10 * kUs);
  ASSERT_EQ(period(), 5u);
  bseam_set_guard(850, 1000);
  for (int i = 0; i < 200; i++) ASSERT_EQ(period(), 5u);
  bseam_set_guard(500, 1000);
  for (int i = 0; i < 49; i++) period();
  EXPECT_EQ(period(), 4u);
}

TEST_F(Dyn2Ctrl, UnderPressureIdleCoresStopBeingLent) {
  task_struct *mc = task("memcached");
  wake_run_sleep(mc, 0, 150 * kUs, 10 * kUs);
  period();
  EXPECT_EQ(bseam_lend_ok(), 0u);
  period();                                      // the next period is calm again
  EXPECT_EQ(bseam_lend_ok(), 1u);
}

TEST_F(Dyn2Ctrl, WakeupsAndSleepsNoLongerMoveCores) {
  std::vector<unsigned> before(8);
  for (unsigned c = 0; c < 8; c++) before[c] = bseam_kicks(c);
  task_struct *mc = task("memcached"), *pr = task("pr", 4);
  bseam_runnable(mc); bseam_runnable(pr);
  bseam_quiescent(mc); bseam_quiescent(pr);
  for (unsigned c = 0; c < 8; c++) EXPECT_EQ(bseam_kicks(c), before[c]) << "cpu " << c;
  EXPECT_EQ(bseam_limit(), 2u);
}

class Dyn2CtrlCapFour : public Dyn2Kernel {
 protected:
  void SetUp() override { boot(8, first(8), 1, 4); }
};
TEST_F(Dyn2CtrlCapFour, GrowthStopsAtTheTestSetSize) {
  task_struct *mc = task("memcached");
  wake_run_sleep(mc, 0, 10 * kMs, 10 * kUs);
  EXPECT_EQ(period(), 4u);
  bseam_set_guard(5000, 1000);
  EXPECT_EQ(period(), 4u) << "even the safety net stops at -c";
}

class Dyn2CtrlSmtOff : public Dyn2Kernel {
 protected:
  void SetUp() override { boot(8, cpus({0, 2, 4, 6}), 1, 8); }
};
TEST_F(Dyn2CtrlSmtOff, TheCapIsTheOnlineCountAndOfflineSiblingsAreSkipped) {
  bseam_set_guard(2000, 1000);
  EXPECT_EQ(period(), 4u);
  EXPECT_EQ(slo_cpus(8), (std::vector<int>{0, 2, 4, 6}));
}

class Dyn2CtrlTuned : public Dyn2Kernel {
  void configure() override { bseam_set_ctrl(kPeriod, 100 * kUs, 0, 0, 0, 5); }
};
TEST_F(Dyn2CtrlTuned, LoaderThresholdsReplaceTheDefaults) {
  task_struct *mc = task("memcached");
  wake_run_sleep(mc, 0, 80 * kUs, 10 * kUs);    // above 50 us but below the configured 100 us
  EXPECT_EQ(period(), 2u);
  wake_run_sleep(mc, 0, 250 * kUs, 10 * kUs);
  EXPECT_EQ(period(), 4u);                        // 250 / 100 = 2 cores
  for (int i = 0; i < 4; i++) EXPECT_EQ(period(), 4u);
  EXPECT_EQ(period(), 3u) << "after the configured 5 calm periods";
}