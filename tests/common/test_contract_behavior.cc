// Behaviour every lab3-style scheduler must have, checked ONLY through the public
// contract: the scheduler_policy_* bridge, the observation/action structs and the
// student_queue_* functions. Nothing here reads a field of student_*_state (those are
// "replace as needed" in the template, so each implementation lays them out differently).
// Each test cites the template TODO it comes from.
#include <gtest/gtest.h>
#include "test_support.h"

namespace
{
  using S = scheduler_policy_state;

  // Call observe() every `step` ns until `until` (a realistic cadence for the kernel).
  uint64_t advance(S& s, uint64_t now, uint64_t until, uint64_t step = t::kMs) {
    while (now < until) { now = std::min(now + step, until); scheduler_policy_observe(&s, now); }
    return now;
  }

  uint32_t dist (uint64_t from, uint64_t to) { return static_cast<uint32_t>(to - from); }
} // namespace

TEST(ContractLoad, ElapsedTimeGoesToExactlyOneCounterUsingTheOldMode) {
  auto s = t::fresh_state(0);
  scheduler_policy_runnable(&s, 1000);                 // slept 1000
  scheduler_policy_running(&s, 4000);                  // waited 3000
  scheduler_policy_stopping(&s, 9000, 5000, 0);        // ran 5000, now sleeping
  auto o = scheduler_policy_observe(&s, 20000);        // slept 11000 more
  EXPECT_EQ(o.sleep_ns, 12000u);
  EXPECT_EQ(o.wait_ns, 3000u);
  EXPECT_EQ(o.run_ns, 5000u);
}

TEST(ContractLoad, StaleEventLeavesTheWholeStateUntouched) {
  auto s = t::fresh_state(0);
  scheduler_policy_running(&s, 5000);
  S before; std::memcpy(&before, &s, sizeof(s));
  EXPECT_EQ(scheduler_policy_stopping(&s, 4000, 100, 0).accepted, 0u);
  EXPECT_EQ(std::memcmp(&before, &s, sizeof(s)), 0);
}

TEST(ContractLoad, HugeGapKeepsCountersExact) {
  auto s = t::fresh_state(0);
  scheduler_policy_running(&s, 0);
  auto o = scheduler_policy_observe(&s, 10 * t::kSec);
  EXPECT_EQ(o.run_ns, 10 * t::kSec);
  EXPECT_LE(o.demand, SCHEDULER_POLICY_SCALE);
}

TEST(ContractLoad, DemandRampsUpWhileRunningAndStaysInScale) {
  auto s = t::fresh_state(0);
  scheduler_policy_running(&s, 0);
  uint32_t prev = 0; uint64_t now = 0;
  for (int i = 0; i < 200; i++) {
    now += t::kMs;
    auto o = scheduler_policy_observe(&s, now);
    ASSERT_GE(o.demand, prev);
    ASSERT_LE(o.demand, SCHEDULER_POLICY_SCALE);
    prev = o.demand;
  }
  EXPECT_GE(prev, 900u);
}

TEST(ContractLoad, WaitingCountsAsDemandButNotAsExecution) {   // "account for runnable waiting"
  auto s = t::fresh_state(0);
  scheduler_policy_runnable(&s, 0);
  advance(s, 0, 200 * t::kMs);
  auto o = scheduler_policy_observe(&s, 200 * t::kMs);
  EXPECT_GE(o.demand, 900u);
  EXPECT_EQ(o.execution, 0u);
}

// The template only says "smooth ... over time": it fixes no time constant (idhibhat uses a
// 20.48 ms half-life, lab3-nail a 16 ms window). So we only check what ANY smoothing must do:
// it does not collapse instantly, and it does forget a long-gone burst.
TEST(ContractLoad, DemandIsSmoothedRatherThanDroppingInstantly) {
  auto s = t::fresh_state(0);
  scheduler_policy_running(&s, 0);
  advance(s, 0, 500 * t::kMs);
  scheduler_policy_quiescent(&s, 500 * t::kMs);
  uint32_t peak = scheduler_policy_observe(&s, 500 * t::kMs).demand;
  auto o = scheduler_policy_observe(&s, 500 * t::kMs + t::kMs);   // 1 ms after it went to sleep
  EXPECT_GT(o.demand, peak / 2);
}

TEST(ContractLoad, DemandFallsBelowHalfWithinAHundredMillisecondsOfSleep) {
  auto s = t::fresh_state(0);
  scheduler_policy_running(&s, 0);
  advance(s, 0, 500 * t::kMs);
  scheduler_policy_quiescent(&s, 500 * t::kMs);
  uint32_t peak = scheduler_policy_observe(&s, 500 * t::kMs).demand;
  advance(s, 500 * t::kMs, 600 * t::kMs);
  auto o = scheduler_policy_observe(&s, 600 * t::kMs);
  EXPECT_LT(o.demand, peak / 2);
}

TEST(ContractLoad, FiftyPercentDutyCycleSettlesNearHalfScale) {
  auto s = t::fresh_state(0);
  uint64_t now = 0;
  for (int i = 0; i < 400; i++) {
    scheduler_policy_running(&s, now);    now += 512 * t::kUs;
    scheduler_policy_quiescent(&s, now);  now += 512 * t::kUs;
  }
  EXPECT_NEAR((double)scheduler_policy_observe(&s, now).demand, 512.0, 60.0);
}

// After one second asleep a formerly 100 % busy task must read as idle.
TEST(ContractLoad, LongSleepDecaysDemandToNearZero) {
  auto s = t::fresh_state(0);
  scheduler_policy_running(&s, 0);
  advance(s, 0, 500 * t::kMs);
  scheduler_policy_quiescent(&s, 500 * t::kMs);
  auto o = scheduler_policy_observe(&s, 500 * t::kMs + 1 * t::kSec);   // one single, late observation
  EXPECT_LT(o.demand, 32u) << "residual demand after 1 s asleep";
}

// =========================== service  (TODO: service.h) =======================
namespace {
struct Ledger {   // Σservice / Σcharge as seen from outside the policy
  S s = t::fresh_state(0); uint64_t now = 0, svc = 0, chg = 0;
  uint64_t slice(uint64_t service, bool runnable) {
    now += 1 + t::kUs; scheduler_policy_running(&s, now); now += service;
    auto a = scheduler_policy_stopping(&s, now, service, runnable);
    svc += service; chg += a.service_charge_ns;
    return a.service_charge_ns;
  }
  int64_t advantage() const { return static_cast<int64_t>(svc) - static_cast<uint64_t>(chg); }
};
}  // namespace

TEST(ContractService, ShortBlockingBurstsGetABoundedAdvantage) {  // "bounded advantage"
  Ledger l;
  for (int i = 0; i < 200; i++) {
    l.slice(100 * t::kUs, /*runnable=*/false);
    ASSERT_LE(l.advantage(), static_cast<int64_t>(SCHEDULER_POLICY_MAX_ADVANTAGE_NS)) << "burst " << i;
  }
  EXPECT_GT(l.advantage(), 0) << "bursts that block should be charged less than they used";
}

TEST(ContractService, AdvantageIsRecoveredWhenTheTaskStaysRunnable) {  // "recover it under load"
  Ledger l;
  for (int i = 0; i < 20; i++) l.slice(100 * t::kUs, false);
  ASSERT_GT(l.advantage(), 0);
  for (int i = 0; i < 300; i++) l.slice(1 * t::kMs, true);
  EXPECT_LE(l.advantage(), static_cast<int64_t>(1 * t::kMs)) << "debt not repaid after 300 ms under load";
}

TEST(ContractService, AdvantageNeverExceedsTheMaximumOnRandomMixes) {
  std::mt19937_64 rng(3);
  for (int round = 0; round < 100; round++) {
    Ledger l;
    for (int i = 0; i < 400; i++) {
      l.slice(1 + rng() % (3 * t::kMs), rng() & 1);
      ASSERT_LE(l.advantage(), static_cast<int64_t>(SCHEDULER_POLICY_MAX_ADVANTAGE_NS));
    }
  }
}

class ContractServiceBounds : public ::testing::TestWithParam<uint64_t> {};
TEST_P(ContractServiceBounds, ChargeIsInsideTheKernelAcceptedRange) {
  for (bool runnable : {false, true}) {
    Ledger l;
    uint64_t c = l.slice(GetParam(), runnable);
    EXPECT_TRUE(t::charge_ok_for_kernel(GetParam(), c))
        << "service=" << GetParam() << " runnable=" << runnable << " charge=" << c;
  }
}
INSTANTIATE_TEST_SUITE_P(Sizes, ContractServiceBounds,
    ::testing::Values(0ULL, 1ULL, 2ULL, 3ULL, 100ULL, 1000ULL, 100 * t::kUs, 1 * t::kMs, 1 * t::kSec));

// ============================ queue  (TODO: queue.h) ==========================
namespace {
student_queue_state mkq(uint64_t vtime) {
  student_queue_state q; std::memset(&q, 0, sizeof(q)); student_queue_init(&q, vtime); return q;
}
}  // namespace

TEST(ContractQueue, StartsAtTheGlobalVirtualTime) {
  auto q = mkq(777);
  EXPECT_EQ(student_queue_position(&q), 777u);
}

TEST(ContractQueue, RunningAlwaysMovesThePositionForward) {
  auto q = mkq(0);
  uint64_t before = student_queue_position(&q);
  student_queue_account(&q, 1 * t::kMs, 1 * t::kMs, 100, 1);
  EXPECT_TRUE(scheduler_policy_vtime_before(before, student_queue_position(&q)));
}

TEST(ContractQueue, HeavierWeightAdvancesSlower) {               // "apply weight"
  auto a = mkq(0), b = mkq(0);
  student_queue_account(&a, 1 * t::kMs, 1 * t::kMs, 100, 1);
  student_queue_account(&b, 1 * t::kMs, 1 * t::kMs, 200, 1);
  double da = dist(0, student_queue_position(&a)), db = dist(0, student_queue_position(&b));
  EXPECT_LT(db, da);
  EXPECT_NEAR(db / da, 0.5, 0.15);
}

TEST(ContractQueue, ASleeperGetsNoMoreThanTheMaximumAdvantageAtWake) {   // "carry the saved discount across one wake"
  std::mt19937_64 rng(17);
  const uint32_t weights[] = {100, 200, 300};
  for (int round = 0; round < 300; round++) {
    auto q = mkq(rng() % 1000);
    uint64_t global = student_queue_position(&q);
    uint32_t w = weights[rng() % 3];
    for (int i = 0; i < 200; i++) {
      uint64_t svc = 1 + rng() % (2 * t::kMs);
      uint64_t chg = svc / (1 + rng() % 3);
      student_queue_account(&q, svc, chg, w, rng() & 1);
      global += 1 + rng() % t::kMs;
      uint64_t pos_before = student_queue_position(&q);
      student_queue_wake(&q, global);
      uint64_t pos = student_queue_position(&q);
      ASSERT_FALSE(scheduler_policy_vtime_before(pos, global - SCHEDULER_POLICY_MAX_ADVANTAGE_NS))
          << "round " << round << " step " << i;
      ASSERT_FALSE(scheduler_policy_vtime_before(pos, pos_before)) << "wake must never move a task back";
    }
  }
}

TEST(ContractQueue, TheDiscountIsConsumedByOneWake) {            // "then consume it"
  auto q = mkq(0);
  student_queue_account(&q, 400 * t::kUs, 200 * t::kUs, 100, /*runnable=*/0);
  student_queue_wake(&q, 10 * t::kMs);
  student_queue_wake(&q, 20 * t::kMs);   // second wake in a row
  EXPECT_FALSE(scheduler_policy_vtime_before(student_queue_position(&q), 20 * t::kMs));
}

TEST(ContractQueue, OrderingSurvivesVirtualTimeWraparound) {
  auto q = mkq(~0ULL - 100);
  uint64_t before = student_queue_position(&q);
  student_queue_account(&q, 400, 400, 100, 1);
  EXPECT_TRUE(scheduler_policy_vtime_before(before, student_queue_position(&q)));
}

// ========================= placement  (TODO: placement.h) ======================
TEST(ContractPlacement, PrefersTheOnlyIdleAllowedCpuOverBusyOnes) {
  auto s = t::fresh_state(0);
  auto p = t::make_placement(4);
  for (int i = 0; i < 4; i++) p.cpus[i].load = 600;
  p.cpus[2].idle = 1; p.cpus[2].load = 0;
  p.prev_cpu = 0;
  EXPECT_EQ(scheduler_policy_select_cpu(&s, &p), 2);
}

TEST(ContractPlacement, KeepsLocalityWhenEverythingIsEquallyIdle) {
  auto s = t::fresh_state(0);
  auto p = t::make_placement(4);
  for (int i = 0; i < 4; i++) p.cpus[i].idle = 1;
  p.prev_cpu = 3;
  EXPECT_EQ(scheduler_policy_select_cpu(&s, &p), 3);
}

TEST(ContractPlacement, NeverLeavesTheAffinityMaskEvenIfOtherCpusAreIdle) {
  auto s = t::fresh_state(0);
  auto p = t::make_placement(4);
  for (int i = 0; i < 4; i++) p.cpus[i].idle = 1;
  p.allowed_mask = 1ULL << 1;
  p.prev_cpu = 3;
  EXPECT_EQ(scheduler_policy_select_cpu(&s, &p), 1);
}