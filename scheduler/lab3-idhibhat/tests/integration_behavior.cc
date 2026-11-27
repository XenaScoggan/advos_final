// lab3-idhibhat behaviour: weighted fairness, wake-up latency of short bursts,
// cpuperf ramp, load-driven placement. These describe THIS policy (fair-share with a
// bounded sleeper bonus); a scheduler with another goal (e.g. latency-critical
// workload wins over best-effort) must not be held to them.
#include <algorithm>
#include <gtest/gtest.h>
#include "test_support.h"

namespace 
{
    double share(const t::Sim::Task &k, uint64_t total) { return (double)k.ran_ns / (double)total; }
    uint64_t max_latency(const t::Sim::Task &k) 
    {
        return k.wake_latency_ns.empty() ? 0 : *std::max_element(k.wake_latency_ns.begin(), k.wake_latency_ns.end());
    }
} // namespace

// ---- fairness ----------------------------------------------------------------
TEST(Fairness, TwoEqualHogsSplitTheCpuEvenly) {
  t::Sim sim; int a = sim.add(100), b = sim.add(100);
  sim.run_for(2 * t::kSec);
  EXPECT_NEAR(share(sim.task(a), 2 * t::kSec), 0.5, 0.02);
  EXPECT_NEAR(share(sim.task(b), 2 * t::kSec), 0.5, 0.02);
  EXPECT_EQ(sim.invalid(), 0u);
}

TEST(Fairness, ShareIsProportionalToWeight) {
  t::Sim sim; int light = sim.add(100), heavy = sim.add(300);
  sim.run_for(4 * t::kSec);
  double ratio = (double)sim.task(heavy).ran_ns / (double)sim.task(light).ran_ns;
  EXPECT_NEAR(ratio, 3.0, 0.15);
}

TEST(Fairness, ManyHogsAllMakeProgress) {
  t::Sim sim; for (int i = 0; i < 8; i++) sim.add(100);
  sim.run_for(2 * t::kSec);
  for (int i = 0; i < 8; i++) EXPECT_NEAR(share(sim.task(i), 2 * t::kSec), 1.0 / 8, 0.02) << "task " << i;
}

TEST(Fairness, LateJoinerDoesNotMonopolizeTheCpu) {
  t::Sim sim; int a = sim.add(100);
  sim.run_for(1 * t::kSec);                    // vtime has advanced a lot
  int b = sim.add(100);                     // enabled at the current global vtime
  uint64_t a0 = sim.task(a).ran_ns;
  sim.run_for(1 * t::kSec);
  uint64_t a_share = sim.task(a).ran_ns - a0;
  EXPECT_NEAR((double)a_share / t::kSec, 0.5, 0.05);
  EXPECT_NEAR((double)sim.task(b).ran_ns / t::kSec, 0.5, 0.05);
}

// ---- latency-sensitive vs batch ---------------------------------------------
TEST(Latency, InteractiveTaskRunsWithinOneSliceOfWakingNextToAHog) {
  t::Sim sim;
  int hog = sim.add(100);
  int ui = sim.add(100, /*burst=*/200 * t::kUs, /*sleep=*/5 * t::kMs);
  sim.run_for(2 * t::kSec);
  const auto &k = sim.task(ui);
  ASSERT_GT(k.wake_latency_ns.size(), 100u);
  EXPECT_LE(max_latency(k), t::Sim::kSlice + 1) << "waited for more than one hog slice";
  EXPECT_GT(share(sim.task(hog), 2 * t::kSec), 0.90) << "hog should keep nearly the whole CPU";
  EXPECT_EQ(sim.invalid(), 0u);
}

TEST(Latency, BlockingTaskIsNotStarvedByManyHogs) {
  t::Sim sim;
  for (int i = 0; i < 4; i++) sim.add(100);
  int ui = sim.add(100, 300 * t::kUs, 4 * t::kMs);
  sim.run_for(3 * t::kSec);
  const auto &k = sim.task(ui);
  uint64_t expected_bursts = 3 * t::kSec / (4 * t::kMs + 300 * t::kUs);
  EXPECT_GT(k.bursts, expected_bursts * 6 / 10);
  // The very first wakeup is a startup tie (every task starts at vtime 0 and ties
  // are broken by creation order), so judge the steady state only.
  std::vector<uint64_t> steady(k.wake_latency_ns.begin() + 1, k.wake_latency_ns.end());
  EXPECT_LE(*std::max_element(steady.begin(), steady.end()), t::Sim::kSlice + 1);
}

TEST(Latency, WakeAdvantageIsBoundedByMaxAdvantage) {
  // However often a task sleeps, it must never sit more than MAX_ADVANTAGE
  // ahead of the global virtual time when it wakes.
  t::Sim sim; sim.add(100);
  int ui = sim.add(100, 100 * t::kUs, 1 * t::kMs);
  for (int i = 0; i < 500; i++) {
    sim.run_for(1 * t::kMs);
    uint64_t pos = student_queue_position(&sim.task(ui).pol.queue);
    uint64_t floor = sim.vtime_now() - SCHEDULER_POLICY_MAX_ADVANTAGE_NS;
    ASSERT_FALSE(scheduler_policy_vtime_before(pos, floor)) << "iteration " << i;
  }
}

TEST(Latency, BurstyTaskThatTurnsIntoAHogLosesItsAdvantage) {
  t::Sim sim;
  int hog = sim.add(100);
  int mixed = sim.add(100, 200 * t::kUs, 2 * t::kMs);
  sim.run_for(1 * t::kSec);                                  // phase 1: bursty
  sim.task(mixed).burst_ns = t::Sim::kForever;               // phase 2: pure CPU hog
  sim.task(mixed).sleep_ns = 0;
  sim.task(mixed).remaining = t::Sim::kForever;
  uint64_t m0 = sim.task(mixed).ran_ns, h0 = sim.task(hog).ran_ns;
  sim.run_for(3 * t::kSec);
  double m = (double)(sim.task(mixed).ran_ns - m0), h = (double)(sim.task(hog).ran_ns - h0);
  EXPECT_NEAR(m / (m + h), 0.5, 0.05) << "debt must be repaid, shares converge";
}

// ---- cpu frequency hint ------------------------------------------------------
TEST(CpuPerf, HogRampsUpAndNeverExceedsScale) {
  t::Sim sim; int hog = sim.add(100);
  sim.run_for(500 * t::kMs);
  EXPECT_GE(sim.task(hog).last_cpuperf, 900u);
  EXPECT_LE(sim.task(hog).max_cpuperf, SCHEDULER_POLICY_SCALE);
  EXPECT_EQ(sim.invalid(), 0u);
}

TEST(CpuPerf, LightTaskStaysWellBelowAHog) {
  t::Sim sim; sim.add(100);
  int ui = sim.add(100, 100 * t::kUs, 10 * t::kMs);
  sim.run_for(1 * t::kSec);
  EXPECT_LT(sim.task(ui).last_cpuperf, 200u);
}

// ---- placement fed by the load tracker ------------------------------------------
TEST(PlacementFromLoad, BusyTaskIsSentToABigIdleCpuAndLightTaskIsNot) {
  auto hog = t::fresh_state(0), light = t::fresh_state(0);
  scheduler_policy_running(&hog, 0);
  scheduler_policy_observe(&hog, 300 * t::kMs);                    // demand -> ~1024
  scheduler_policy_runnable(&light, 0);
  scheduler_policy_running(&light, 0);
  scheduler_policy_stopping(&light, 100 * t::kUs, 100 * t::kUs, 0);   // tiny burst
  scheduler_policy_quiescent(&light, 100 * t::kUs);

  auto p = t::make_placement(4);
  p.cpus[0].capacity = p.cpus[1].capacity = 256;
  p.cpus[2].capacity = p.cpus[3].capacity = 1024;
  for (int i = 0; i < 4; i++) p.cpus[i].idle = 1;
  p.prev_cpu = 0;

  p.now_ns = 300 * t::kMs;
  int32_t hog_cpu = scheduler_policy_select_cpu(&hog, &p);
  EXPECT_TRUE(hog_cpu == 2 || hog_cpu == 3) << hog_cpu;

  p.now_ns = 400 * t::kUs;
  EXPECT_EQ(scheduler_policy_select_cpu(&light, &p), 0) << "light task stays on its idle CPU";
}