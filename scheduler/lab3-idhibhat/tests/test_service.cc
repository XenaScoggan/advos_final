#include <gtest/gtest.h>
#include "test_support.h"

namespace
{
    student_service_state fresh()
    {
        student_service_state s; std::memset(&s, 0, sizeof(s)); student_service_init(&s); return s;
    }

    uint64_t charge(student_service_state& s, uint64_t service, bool runnable)
    {
        scheduler_policy_observation o = t::make_obs(0);
        return student_service_charge(&s, &o, service, runnable);
    }

    int64_t owed(const student_service_state &s) { return (int64_t)s.cum_service - (int64_t)s.cum_charge; }
} // namespace

// Same remark as LoadInit.InitClearsPartialPeriodAccumulators: init only clears
// `reserved`, so cum_service / cum_charge are garbage outside zero-filled task storage.
TEST(ServiceInit, InitClearsCumulativeCounters) {
  student_service_state s; std::memset(&s, 0xAB, sizeof(s));
  student_service_init(&s);
  EXPECT_EQ(s.cum_service, 0u);
  EXPECT_EQ(s.cum_charge, 0u);
}

TEST(ServiceCharge, BlockingBurstIsChargedHalf) {
  auto s = fresh();
  EXPECT_EQ(charge(s, 400 * t::kUs, /*runnable=*/false), 200 * t::kUs);
}

TEST(ServiceCharge, SustainedWorkWithNoDebtIsChargedAtFaceValue) {
  auto s = fresh();
  EXPECT_EQ(charge(s, 1 * t::kMs, true), 1 * t::kMs);
  EXPECT_EQ(charge(s, 1 * t::kMs, true), 1 * t::kMs);
  EXPECT_EQ(owed(s), 0);
}

TEST(ServiceCharge, DiscountIsRepaidWhenTaskStaysRunnable) {
  auto s = fresh();
  charge(s, 400 * t::kUs, false);              // owes 200 us
  EXPECT_EQ(owed(s), (int64_t)(200 * t::kUs));
  EXPECT_EQ(charge(s, 100 * t::kUs, true), 200 * t::kUs);  // surcharge while in debt
  EXPECT_EQ(owed(s), (int64_t)(100 * t::kUs));
}

TEST(ServiceCharge, DebtEventuallyReturnsToZero) {
  auto s = fresh();
  for (int i = 0; i < 5; i++) charge(s, 400 * t::kUs, false);
  for (int i = 0; i < 100 && s.cum_service > s.cum_charge; i++) charge(s, 1 * t::kMs, true);
  EXPECT_GE(s.cum_charge, s.cum_service);
}

TEST(ServiceCharge, AdvantageNeverExceedsMaximum) {
  auto s = fresh();
  for (int i = 0; i < 10000; i++) {
    charge(s, 100 * t::kUs, false);  // endless run of short blocking bursts
    EXPECT_LE(owed(s), (int64_t)SCHEDULER_POLICY_MAX_ADVANTAGE_NS) << "iteration " << i;
  }
  // ... and the cap is actually reached (the advantage is not silently disabled).
  EXPECT_GT(owed(s), (int64_t)(SCHEDULER_POLICY_MAX_ADVANTAGE_NS / 2));
}

TEST(ServiceCharge, ZeroServiceChargesNothing) {
  auto s = fresh();
  EXPECT_EQ(charge(s, 0, true), 0u);
  EXPECT_EQ(charge(s, 0, false), 0u);
}

// The kernel side rejects charges outside [ceil(service/4), 4*service] and counts
// them in the INVALID stat (the live check then fails). Pure policy must stay inside.
class ServiceKernelBounds : public ::testing::TestWithParam<uint64_t> {};
TEST_P(ServiceKernelBounds, ChargeStaysInsideKernelAcceptedRange) {
  const uint64_t service = GetParam();
  for (bool runnable : {false, true}) {
    auto s = fresh();
    uint64_t c = charge(s, service, runnable);
    EXPECT_TRUE(t::charge_ok_for_kernel(service, c))
        << "service=" << service << " runnable=" << runnable << " charge=" << c;
  }
}

INSTANTIATE_TEST_SUITE_P(Sizes, ServiceKernelBounds,
    ::testing::Values(1ULL, 2ULL, 3ULL, 100ULL, 1000ULL, 100 * t::kUs, 1 * t::kMs, 1 * t::kSec));

TEST(ServiceProperty, RandomSequencesStayInsideKernelRangeAndKeepAdvantageBound) {
  std::mt19937_64 rng(42);
  for (int round = 0; round < 200; round++) {
    auto s = fresh();
    for (int i = 0; i < 500; i++) {
      uint64_t service = 1 + rng() % (3 * t::kMs);
      bool runnable = rng() & 1;
      uint64_t c = charge(s, service, runnable);
      ASSERT_TRUE(t::charge_ok_for_kernel(service, c))
          << "service=" << service << " runnable=" << runnable << " charge=" << c;
      ASSERT_LE(owed(s), (int64_t)SCHEDULER_POLICY_MAX_ADVANTAGE_NS);
    }
  }
}