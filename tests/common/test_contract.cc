// Scheduler-agnostic contract: only uses the supplied adapter (scheduler_policy.h)
// and the queue helpers the kernel side calls. Any scheduler that provides them is
// checked against the rules scx_*.bpf.c enforces at runtime (INVALID stat).
#include <gtest/gtest.h>
#include "test_support.h"

TEST(Contract, FreshStateObservesIdle) {
  auto s = t::fresh_state(0);
  auto o = scheduler_policy_observe(&s, 10 * t::kMs);
  EXPECT_EQ(o.run_ns, 0u);
  EXPECT_EQ(o.sleep_ns, 10 * t::kMs);
  EXPECT_EQ(scheduler_policy_load(&s, 10 * t::kMs), 0u);
}

TEST(Contract, ObservationsAndCpuperfStayWithinScale) {
  std::mt19937_64 rng(11);
  for (int round = 0; round < 100; round++) {
    auto s = t::fresh_state(0);
    uint64_t now = 0;
    for (int i = 0; i < 300; i++) {
      now += rng() % (3 * t::kMs);
      switch (rng() % 4) {
        case 0: scheduler_policy_runnable(&s, now); break;
        case 1: scheduler_policy_quiescent(&s, now); break;
        case 2: {
          auto a = scheduler_policy_running(&s, now);
          ASSERT_LE(a.cpuperf, SCHEDULER_POLICY_SCALE);
          break;
        }
        default: {
          auto o = scheduler_policy_observe(&s, now);
          ASSERT_LE(o.demand, SCHEDULER_POLICY_SCALE);
          ASSERT_LE(o.execution, SCHEDULER_POLICY_SCALE);
          ASSERT_EQ(o.run_ns + o.wait_ns + o.sleep_ns, now);
        }
      }
    }
  }
}

TEST(Contract, StoppingChargeIsAcceptedByTheKernelSideCheck) {
  std::mt19937_64 rng(5);
  for (int round = 0; round < 100; round++) {
    auto s = t::fresh_state(0);
    uint64_t now = 0;
    for (int i = 0; i < 300; i++) {
      now += 1 + rng() % t::kMs;
      scheduler_policy_running(&s, now);
      uint64_t service = 1 + rng() % (2 * t::kMs);
      now += service;
      auto a = scheduler_policy_stopping(&s, now, service, rng() & 1);
      ASSERT_EQ(a.accepted, 1u);
      ASSERT_TRUE(t::charge_ok_for_kernel(service, a.service_charge_ns))
          << "service=" << service << " charge=" << a.service_charge_ns;
    }
  }
}

TEST(Contract, SelectCpuReturnsAnAllowedCpu) {
  std::mt19937_64 rng(9);
  for (int round = 0; round < 3000; round++) {
    auto s = t::fresh_state(0);
    scheduler_policy_running(&s, 0);
    unsigned nr = 1 + rng() % 16;
    auto p = t::make_placement(nr);
    p.now_ns = rng() % (100 * t::kMs);
    p.allowed_mask = 0;
    while (!(p.allowed_mask & ((1ULL << nr) - 1))) p.allowed_mask = rng() & ((1ULL << nr) - 1);
    for (unsigned i = 0; i < nr; i++) {
      p.cpus[i].capacity = 1 + rng() % 1024;
      p.cpus[i].load = rng() % 1025;
      p.cpus[i].idle = rng() & 1;
    }
    p.prev_cpu = (int32_t)(rng() % (nr + 1));
    if ((uint32_t)p.prev_cpu >= nr) p.prev_cpu = 0;
    int32_t cpu = scheduler_policy_select_cpu(&s, &p);
    ASSERT_GE(cpu, 0);
    ASSERT_LT((uint32_t)cpu, nr);
    ASSERT_TRUE(p.allowed_mask >> cpu & 1) << "cpu " << cpu << " mask " << p.allowed_mask;
  }
}
