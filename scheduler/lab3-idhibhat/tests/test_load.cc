#include <gtest/gtest.h>
#include "test_support.h"

// ---- init -----------------------------------------------------------------
TEST(LoadInit, StartsSleepingWithZeroCounters) {
    auto s = t::fresh_state(1234);
    EXPECT_EQ(s.load.last_ns, 1234u);
    EXPECT_EQ(s.load.mode, (uint32_t)SCHEDULER_POLICY_SLEEPING);
    EXPECT_EQ(s.load.run_ns + s.load.wait_ns + s.load.sleep_ns, 0u);
    EXPECT_EQ(s.load.demand, 0u);
    EXPECT_EQ(s.load.execution, 0u);
}

// student_load_init() must leave the *whole* struct in a clean state. In the
// kernel BPF task storage is zero-filled so it works by accident; any other
// caller (simulator, unit tests) gets garbage in curr_* if init does not zero them.
TEST(LoadInit, InitClearsPartialPeriodAccumulators) {
  student_load_state s;
  std::memset(&s, 0xAB, sizeof(s));
  student_load_init(&s, 0);
  EXPECT_EQ(s.curr_wait, 0u);
  EXPECT_EQ(s.curr_run, 0u);
  EXPECT_EQ(s.curr_sleep, 0u);
}

// ---- cumulative counters --------------------------------------------------
TEST(LoadCounters, ElapsedGoesToOldModeCounter) {
    student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
    student_load_event(&s, 100, SCHEDULER_POLICY_WAITING); // slept 100
    student_load_event(&s, 400, SCHEDULER_POLICY_EXECUTING); // waited 300
    student_load_event(&s, 1000, SCHEDULER_POLICY_SLEEPING); // ran 600
    EXPECT_EQ(s.sleep_ns, 100u);
    EXPECT_EQ(s.wait_ns, 300u);
    EXPECT_EQ(s.run_ns, 600u);
}

TEST(LoadCounters, StaleEventIsRejectedAndChangesNothing) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
  student_load_event(&s, 5000, SCHEDULER_POLICY_EXECUTING);
  student_load_state before = s;
  EXPECT_EQ(student_load_event(&s, 4000, SCHEDULER_POLICY_SLEEPING), 0u);
  EXPECT_EQ(std::memcmp(&before, &s, sizeof(s)), 0);
}

TEST(LoadCounters, SameTimestampEventStillSwitchesMode) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 100);
  EXPECT_EQ(student_load_event(&s, 100, SCHEDULER_POLICY_WAITING), 1u);
  EXPECT_EQ(s.mode, (uint32_t)SCHEDULER_POLICY_WAITING);
  EXPECT_EQ(s.sleep_ns + s.wait_ns + s.run_ns, 0u);
}

TEST(LoadCounters, HugeGapKeepsCountersExactAndTerminates) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
  student_load_event(&s, 0, SCHEDULER_POLICY_EXECUTING);
  student_load_event(&s, 10 * t::kSec, SCHEDULER_POLICY_SLEEPING);
  EXPECT_EQ(s.run_ns, 10 * t::kSec);
  EXPECT_LE(s.demand, SCHEDULER_POLICY_SCALE);
}

// ---- EWMA -------------------------------------------------------------------
TEST(LoadEwma, ExactValueAfterOneFullBusyPeriod) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
  student_load_event(&s, 0, SCHEDULER_POLICY_EXECUTING);
  student_load_update(&s, PERIOD);
  // sample = 1024, demand = 1024 * (10000-9659) / 10000 = 34
  EXPECT_EQ(s.demand, 34u);
  EXPECT_EQ(s.execution, 34u);
}

TEST(LoadEwma, WaitingCountsAsDemandButNotAsExecution) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
  student_load_event(&s, 0, SCHEDULER_POLICY_WAITING);
  for (uint64_t t = t::kMs; t <= 200 * t::kMs; t += t::kMs) student_load_update(&s, t);  // realistic cadence
  EXPECT_GT(s.demand, 900u);
  EXPECT_EQ(s.execution, 0u);
}

TEST(LoadEwma, ConvergesToFullScaleWhenAlwaysRunningAndNeverExceedsIt) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
  student_load_event(&s, 0, SCHEDULER_POLICY_EXECUTING);
  uint32_t prev = 0;
  for (uint64_t t = PERIOD; t <= 500 * t::kMs; t += PERIOD) {
    student_load_update(&s, t);
    EXPECT_GE(s.demand, prev);
    EXPECT_LE(s.demand, SCHEDULER_POLICY_SCALE);
    prev = s.demand;
  }
  // Integer truncation in ewma_update() makes ~995 the practical ceiling, not 1024.
  EXPECT_GE(s.demand, 990u);
}

TEST(LoadEwma, HalfLifeIsAboutTwentyMilliseconds) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
  student_load_event(&s, 0, SCHEDULER_POLICY_EXECUTING);
  student_load_event(&s, 500 * t::kMs, SCHEDULER_POLICY_SLEEPING);
  uint32_t peak = s.demand;
  student_load_update(&s, 500 * t::kMs + 20 * t::kMs + 480 * t::kUs);  // 20 periods
  EXPECT_NEAR((double)s.demand, peak / 2.0, peak * 0.08);
}

TEST(LoadEwma, FiftyPercentDutyCycleSettlesNearHalfScale) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
  uint64_t now = 0;
  for (int i = 0; i < 400; i++) {  // 500us run / 524us sleep per period
    student_load_event(&s, now, SCHEDULER_POLICY_EXECUTING);
    now += PERIOD / 2;
    student_load_event(&s, now, SCHEDULER_POLICY_SLEEPING);
    now += PERIOD / 2;
  }
  EXPECT_NEAR((double)s.demand, 512.0, 40.0);
}

// One single long gap: only 64 periods (~65 ms) of the filter are applied, the rest
// of the gap is dropped, so the EWMA lags behind the (exactly counted) cumulative time.
TEST(LoadEwma, SingleLongGapStillConvergesTowardTheTrueDemand) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
  student_load_event(&s, 0, SCHEDULER_POLICY_WAITING);
  student_load_update(&s, 200 * t::kMs);
  EXPECT_GT(s.demand, 990u) << "200 ms of pure waiting in one update";
}

// A task that was 100% busy and then sleeps for a long time should read as idle.
// The 64-iteration cap in student_load_update() only decays 64 periods (~65 ms),
// so after a 1 s sleep ~11 % of the old demand is still reported.
TEST(LoadEwma, LongSleepDecaysDemandToNearZero) {
  student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
  student_load_event(&s, 0, SCHEDULER_POLICY_EXECUTING);
  student_load_event(&s, 500 * t::kMs, SCHEDULER_POLICY_SLEEPING);
  student_load_update(&s, 500 * t::kMs + 1 * t::kSec);
  EXPECT_LT(s.demand, 32u) << "residual demand after 1 s of sleep";
}

// ---- randomized invariants --------------------------------------------------
TEST(LoadProperty, RandomEventStreamsKeepInvariants) {
  std::mt19937_64 rng(0xC0FFEE);
  for (int round = 0; round < 200; round++) {
    student_load_state s; std::memset(&s, 0, sizeof(s)); student_load_init(&s, 0);
    uint64_t now = 0;
    for (int i = 0; i < 300; i++) {
      uint64_t dt = rng() % 3 == 0 ? rng() % (50 * t::kMs) : rng() % (2 * t::kMs);
      now += dt;
      student_load_event(&s, now, rng() % 3);
      EXPECT_EQ(s.run_ns + s.wait_ns + s.sleep_ns, now) << "time conservation";
      EXPECT_LE(s.demand, SCHEDULER_POLICY_SCALE);
      EXPECT_LE(s.execution, s.demand) << "running time is a subset of runnable time";
      EXPECT_LT(s.curr_run + s.curr_wait + s.curr_sleep, (uint32_t)PERIOD);
    }
  }
}