#include <gtest/gtest.h>
#include "test_support.h"

namespace
{
    student_queue_state fresh(uint64_t vtime = 0)
    {
        student_queue_state q; std::memset(&q, 0, sizeof(q)); student_queue_init(&q, vtime); return q;
    }
} // namespace

TEST(QueueInit, StartsAtGlobalVtimeWithoutCredit) {
  auto q = fresh(777);
  EXPECT_EQ(student_queue_position(&q), 777u);
  EXPECT_EQ(q.wake_credit, 0u);
}

TEST(QueueAccount, ReferenceWeightAdvancesByCharge) {
  auto q = fresh(0);
  student_queue_account(&q, 1000, 1000, 100, 1);
  EXPECT_EQ(student_queue_position(&q), 1000u);
}

TEST(QueueAccount, HeavierWeightAdvancesSlower) {
  auto a = fresh(0), b = fresh(0);
  student_queue_account(&a, 1000, 1000, 100, 1);
  student_queue_account(&b, 1000, 1000, 200, 1);
  EXPECT_EQ(student_queue_position(&b), 500u);
  EXPECT_LT(student_queue_position(&b), student_queue_position(&a));
}

TEST(QueueAccount, ResultIsRoundedUpSoPositionAlwaysMoves) {
  auto q = fresh(0);
  student_queue_account(&q, 1, 1, 10000, 1);   // 1*100/10000 -> rounds up to 1
  EXPECT_EQ(student_queue_position(&q), 1u);
}

TEST(QueueAccount, BlockingRunSavesOnlyThisRunsDiscount) {
  auto q = fresh(0);
  student_queue_account(&q, 400, 200, 100, /*runnable=*/0);
  EXPECT_EQ(q.wake_credit, 200u);
  student_queue_account(&q, 400, 400, 100, 0);          // no discount this time
  EXPECT_EQ(q.wake_credit, 0u) << "earlier credit must not accumulate";
}

TEST(QueueAccount, StayingRunnableForfeitsCredit) {
  auto q = fresh(0);
  student_queue_account(&q, 400, 200, 100, 0);
  student_queue_account(&q, 400, 400, 100, 1);
  EXPECT_EQ(q.wake_credit, 0u);
}

TEST(QueueWake, SleeperIsPlacedAtMostCreditBehindGlobalVtime) {
  auto q = fresh(0);
  student_queue_account(&q, 400, 200, 100, 0);   // position 200, credit 200
  student_queue_wake(&q, 10000);
  EXPECT_EQ(student_queue_position(&q), 10000u - 200u);
  EXPECT_EQ(q.wake_credit, 0u) << "credit is spent by one wake";
}

TEST(QueueWake, SecondWakeGetsNoBonus) {
  auto q = fresh(0);
  student_queue_account(&q, 400, 200, 100, 0);
  student_queue_wake(&q, 10000);
  student_queue_wake(&q, 20000);
  EXPECT_EQ(student_queue_position(&q), 20000u);
}

TEST(QueueWake, TaskAheadOfFloorKeepsItsPosition) {
  auto q = fresh(50000);
  student_queue_account(&q, 400, 200, 100, 0);   // position 50200
  student_queue_wake(&q, 10000);
  EXPECT_EQ(student_queue_position(&q), 50200u);
}

TEST(QueueWake, LongSleeperCannotBankMoreThanOneRunsDiscount) {
  auto q = fresh(0);
  student_queue_account(&q, 100 * t::kUs, 50 * t::kUs, 100, 0);
  student_queue_wake(&q, 1000 * t::kSec);   // slept "forever"
  EXPECT_GE(student_queue_position(&q), 1000 * t::kSec - 50 * t::kUs);
}

TEST(QueueWake, WorksAcrossVtimeWraparound) {
  auto q = fresh(~0ULL - 100);
  student_queue_account(&q, 400, 400, 100, 1);   // position wraps past 2^64
  EXPECT_TRUE(scheduler_policy_vtime_before(~0ULL - 100, student_queue_position(&q)));
  student_queue_wake(&q, 1000);                  // global vtime also wrapped
  EXPECT_FALSE(scheduler_policy_vtime_before(student_queue_position(&q), 1000 - q.wake_credit));
}

// Zero weight divides by zero (and weight-1 underflows): the kernel only passes
// p->scx.weight (>= 1). Document the precondition rather than pretend to handle it.
TEST(QueueAccount, PreconditionWeightIsAtLeastOne) {
  auto q = fresh(0);
  student_queue_account(&q, 1000, 1000, 1, 1);
  EXPECT_EQ(student_queue_position(&q), 100000u);  // weight 1 = 100x slower share
}
