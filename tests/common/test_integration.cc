#include <gtest/gtest.h>
#include "test_support.h"

// ---- stale / reordered events -------------------------------------------------
// Only the public adapter is used here: whatever fields an implementation keeps, a
// rejected (out-of-order) stopping event must not change any of its state.
TEST(Adapter, StaleStoppingLeavesTheWholeStateUntouched) {
    auto s = t::fresh_state(0);
    scheduler_policy_runnable(&s, 1000);
    scheduler_policy_running(&s, 2000);
    auto ok = scheduler_policy_stopping(&s, 5000, 3000, 0);
    ASSERT_EQ(ok.accepted, 1u);
    scheduler_policy_state before;
    std::memcpy(&before, &s, sizeof(s));
    auto stale = scheduler_policy_stopping(&s, 4000, 3000, 0);
    EXPECT_EQ(stale.accepted, 0u);
    EXPECT_EQ(stale.service_charge_ns, 0u);
    EXPECT_EQ(std::memcmp(&before, &s, sizeof(s)), 0);
}

TEST(Adapter, ObserveIsIdempotentAtTheSameTimestamp) {
    auto s = t::fresh_state(0);
    scheduler_policy_running(&s, 100);
    auto a = scheduler_policy_observe(&s, 7 * t::kMs);
    auto b = scheduler_policy_observe(&s, 7 * t::kMs);
    EXPECT_EQ(std::memcmp(&a, &b, sizeof(a)), 0);
}

// ---- long randomized soak -------------------------------------------------------
TEST(Soak, RandomWorkloadMixKeepsEveryInvariant) {
    std::mt19937_64 rng(2024);
    for (int round = 0; round < 20; round++)
    {
        t::Sim sim;
        int n = 2 + rng() % 6;
        for (int i = 0; i < n; i++)
        {
            uint32_t w = 25 + rng() % 400;
            if (rng() % 3 == 0) sim.add(w);
            else sim.add(w, 50 * t::kUs + rng() % (3 * t::kMs), 100 * t::kUs + rng() % (20 * t::kMs));
        }
        
        sim.run_for(1 * t::kSec);
        EXPECT_EQ(sim.invalid(), 0u) << "round " << round;
        uint64_t total = 0;
        for (int i = 0; i < n; i++)
        {
            EXPECT_LE(sim.task(i).max_cpuperf, SCHEDULER_POLICY_SCALE);
            total += sim.task(i).ran_ns;
        }
        EXPECT_LE(total, 1 * t::kSec + t::Sim::kSlice) << "CPU cannot run more than 100 %";
    }
    
}