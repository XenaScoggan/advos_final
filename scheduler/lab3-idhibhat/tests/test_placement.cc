#include <gtest/gtest.h>
#include "test_support.h"

namespace 
{
    int32_t select(uint32_t demand, const scheduler_policy_placement& p) 
    {
        auto o = t::make_obs(demand);
        return student_placement_select(&o, &p);
    }

    bool allowed(int32_t cpu, const scheduler_policy_placement& p) 
    {
        return cpu >= 0 && (uint32_t)cpu < p.nr_cpus && (p.allowed_mask >> cpu & 1);
    }
} // namespace

TEST(PlacementIdle, PicksTheOnlyIdleCpu) {
  auto p = t::make_placement(4);
  p.cpus[2].idle = 1;
  p.prev_cpu = 0;
  EXPECT_EQ(select(100, p), 2);
}

TEST(PlacementIdle, PrefersPreviousCpuWhenIdleAndBigEnough) {
  auto p = t::make_placement(4);
  for (int i = 0; i < 4; i++) p.cpus[i].idle = 1;
  p.prev_cpu = 1;
  EXPECT_EQ(select(100, p), 1);
}

TEST(PlacementIdle, SkipsIdleCpuOutsideAffinity) {
  auto p = t::make_placement(4);
  p.cpus[1].idle = p.cpus[3].idle = 1;
  p.allowed_mask = 1ULL << 3;
  EXPECT_EQ(select(100, p), 3);
}

TEST(PlacementIdle, HighDemandTaskGoesToBigIdleCpu) {
  auto p = t::make_placement(4);
  p.cpus[0].capacity = p.cpus[1].capacity = 256;   // little
  p.cpus[2].capacity = p.cpus[3].capacity = 1024;  // big
  for (int i = 0; i < 4; i++) p.cpus[i].idle = 1;
  p.prev_cpu = 0;
  int32_t cpu = select(900, p);
  EXPECT_TRUE(cpu == 2 || cpu == 3) << "got cpu " << cpu;
}

TEST(PlacementIdle, DemandAboveEveryCapacityFallsBackToLargestIdle) {
  auto p = t::make_placement(3);
  p.cpus[0].capacity = 128; p.cpus[1].capacity = 512; p.cpus[2].capacity = 256;
  for (int i = 0; i < 3; i++) p.cpus[i].idle = 1;
  EXPECT_EQ(select(1024, p), 1);
}

TEST(PlacementBusy, PicksLowestPressureCpu) {
  auto p = t::make_placement(3);
  p.cpus[0].load = 900; p.cpus[1].load = 100; p.cpus[2].load = 600;
  p.prev_cpu = 0;
  EXPECT_EQ(select(100, p), 1);
}

TEST(PlacementBusy, PressureIsCapacityNormalized) {
  auto p = t::make_placement(2);
  p.cpus[0].capacity = 256;  p.cpus[0].load = 256;   // pressure 1024
  p.cpus[1].capacity = 1024; p.cpus[1].load = 512;   // pressure 512
  p.prev_cpu = 0;
  EXPECT_EQ(select(100, p), 1);
}

TEST(PlacementBusy, StaysOnPreviousCpuWithinMargin) {
  auto p = t::make_placement(2);
  p.cpus[0].load = 300; p.cpus[1].load = 200;   // diff 100 < 128
  p.prev_cpu = 0;
  EXPECT_EQ(select(100, p), 0);
}

TEST(PlacementBusy, MigratesWhenPreviousCpuIsClearlyWorse) {
  auto p = t::make_placement(2);
  p.cpus[0].load = 500; p.cpus[1].load = 100;   // diff 400 > 128
  p.prev_cpu = 0;
  EXPECT_EQ(select(100, p), 1);
}

TEST(PlacementBusy, PreviousCpuOutsideAffinityIsNeverChosen) {
  auto p = t::make_placement(3);
  p.allowed_mask = 0b110;
  p.cpus[0].load = 0; p.cpus[1].load = 400; p.cpus[2].load = 500;
  p.prev_cpu = 0;
  EXPECT_EQ(select(100, p), 1);
}

TEST(PlacementEdge, NegativePreviousCpuIsHandled) {
  auto p = t::make_placement(2);
  p.prev_cpu = SCHEDULER_POLICY_NO_CPU;
  p.cpus[1].idle = 1;
  EXPECT_EQ(select(10, p), 1);
}

TEST(PlacementEdge, EmptyAffinityNeverReturnsADisallowedCpu) {
  auto p = t::make_placement(4);
  p.allowed_mask = 0;
  int32_t cpu = select(100, p);
  EXPECT_FALSE(allowed(cpu, p)) << "caller must be able to detect it (got " << cpu << ")";
}

TEST(PlacementEdge, IgnoresCpusBeyondNrCpus) {
  auto p = t::make_placement(2);
  p.allowed_mask = ~0ULL;
  p.cpus[5].idle = 1; p.cpus[5].capacity = 1024;
  p.cpus[0].load = 10; p.cpus[1].load = 900;
  EXPECT_EQ(select(100, p), 0);
}

TEST(PlacementProperty, ResultIsAlwaysAnAllowedCpuWhenOneExists) {
  std::mt19937_64 rng(7);
  for (int round = 0; round < 5000; round++) {
    unsigned nr = 1 + rng() % 16;
    auto p = t::make_placement(nr);
    p.allowed_mask = 0;
    while (!(p.allowed_mask & ((1ULL << nr) - 1))) p.allowed_mask = rng() & ((1ULL << nr) - 1);
    for (unsigned i = 0; i < nr; i++) {
      p.cpus[i].capacity = 1 + rng() % 1024;
      p.cpus[i].load = rng() % 1025;
      p.cpus[i].idle = rng() & 1;
    }
    p.prev_cpu = (int32_t)(rng() % (nr + 2)) - 1;
    uint32_t demand = rng() % 1025;
    int32_t cpu = select(demand, p);
    ASSERT_TRUE(allowed(cpu, p)) << "round " << round << " got " << cpu;
    ASSERT_EQ(cpu, select(demand, p)) << "must be deterministic";
  }
}