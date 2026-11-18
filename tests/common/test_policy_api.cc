#include <gtest/gtest.h>
#include "test_support.h"

TEST(PolicyApi, StateFitsKernelBudget) {
    static_assert(sizeof(scheduler_policy_state) <= SCHEDULER_POLICY_STATE_MAX_BYTES);
    SUCCEED();
}

TEST(PolicyApi, SaturatingAdd) {
    EXPECT_EQ(scheduler_policy_saturating_add(1, 2), 3u);
    EXPECT_EQ(scheduler_policy_saturating_add(~0ULL, 1), ~0ULL);
    EXPECT_EQ(scheduler_policy_saturating_add(~0ULL, ~0ULL), ~0ULL);
    EXPECT_EQ(scheduler_policy_saturating_add(~0ULL - 5, 5), ~0ULL);
    EXPECT_EQ(scheduler_policy_saturating_add(0, 0), 0u);
}

TEST(PolicyApi, ServiceIsCapacityNormalized) {
    EXPECT_EQ(scheduler_policy_service(1000, 1024), 1000u);
    EXPECT_EQ(scheduler_policy_service(1000, 512), 500);
    EXPECT_EQ(scheduler_policy_service(0, 1024), 0u);
    EXPECT_EQ(scheduler_policy_service(1000, 0), 0u);
    // Largest documented input must not overflow 64 bits.
    EXPECT_EQ(scheduler_policy_service(SCHEDULER_POLICY_MAX_SERVICE_NS, 1024), SCHEDULER_POLICY_MAX_SERVICE_NS);
}

TEST(PolicyApi, VtimeBeforeBasic) {
  EXPECT_EQ(scheduler_policy_vtime_before(1, 2), 1u);
  EXPECT_EQ(scheduler_policy_vtime_before(2, 1), 0u);
  EXPECT_EQ(scheduler_policy_vtime_before(5, 5), 0u);
}

TEST(PolicyApi, VtimeBeforeSurvivesWraparound) {
    const uint64_t near_max = ~0ULL - 10;
    const uint64_t wrapped = 20; // numerically tiny but logically *after* near_max
    EXPECT_EQ(scheduler_policy_vtime_before(near_max, wrapped), 1u);
    EXPECT_EQ(scheduler_policy_vtime_before(wrapped, near_max), 0u);
}