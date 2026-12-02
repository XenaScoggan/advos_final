// Host tests of include/dyn2_controller.h, the header scx_dyn2.bpf.c runs from its bpf_timer.
#include <gtest/gtest.h>

#include <cstdint>

extern "C" {
#include "dyn2_controller.h"
}

namespace {

constexpr u32 kCap = 8;
constexpr u32 kFloor = 1;

struct Dyn2Controller : ::testing::Test {
  dyn2_ctrl_cfg cfg{};
  dyn2_ctrl c{};

  void SetUp() override {
    dyn2_ctrl_cfg_default(&cfg, kFloor, kCap);
    c.n = 2;
    c.calm = 0;
  }

  static dyn2_signal sig(u64 delay_ns, u32 util, u32 p99 = 0, u32 slo = 0) {
    return dyn2_signal{delay_ns, util, p99, slo};
  }
  dyn2_signal calm() const { return sig(cfg.delay_lo_ns / 2, cfg.util_lo_pct / 2); }
  dyn2_signal band() const { return sig((cfg.delay_lo_ns + cfg.delay_hi_ns) / 2, 50); }
  u32 step(const dyn2_signal &s) { return dyn2_ctrl_step(&c, &cfg, &s); }
};

// ---- configuration -------------------------------------------------------------------------

TEST(Dyn2ControllerCfg, DefaultsAreTheDocumentedOnes) {
  dyn2_ctrl_cfg cfg{};
  dyn2_ctrl_cfg_default(&cfg, 2, 8);
  EXPECT_EQ(cfg.delay_hi_ns, DYN2_DELAY_HI_NS);
  EXPECT_EQ(cfg.delay_lo_ns, DYN2_DELAY_LO_NS);
  EXPECT_LT(cfg.delay_lo_ns, cfg.delay_hi_ns);
  EXPECT_LT(cfg.util_lo_pct, cfg.util_hi_pct);
  EXPECT_EQ(cfg.floor, 2u);
  EXPECT_EQ(cfg.cap, 8u);
}

TEST(Dyn2ControllerCfg, FloorIsAtLeastOneAndAtMostTheCap) {
  dyn2_ctrl_cfg cfg{};
  dyn2_ctrl_cfg_default(&cfg, 0, 8);
  EXPECT_EQ(cfg.floor, 1u);
  dyn2_ctrl_cfg_default(&cfg, 12, 8);
  EXPECT_EQ(cfg.floor, 8u);
  dyn2_ctrl_cfg_default(&cfg, 1, 0);
  EXPECT_EQ(cfg.cap, 1u);
  EXPECT_EQ(cfg.floor, 1u);
}

// ---- growing --------------------------------------------------------------------------------

TEST_F(Dyn2Controller, DelayAboveHighAddsACoreInTheSamePeriod) {
  EXPECT_EQ(step(sig(cfg.delay_hi_ns + 1, 10)), 3u);
}

TEST_F(Dyn2Controller, DelayExactlyAtHighDoesNotGrow) {
  EXPECT_EQ(step(sig(cfg.delay_hi_ns, 10)), 2u);
}

TEST_F(Dyn2Controller, OneCorePerMultipleOfTheHighThreshold) {
  EXPECT_EQ(step(sig(3 * cfg.delay_hi_ns, 10)), 5u);  // 2 + 3
}

TEST_F(Dyn2Controller, UtilisationAboveHighAddsOneCoreEvenWithNoQueueing) {
  EXPECT_EQ(step(sig(0, cfg.util_hi_pct + 1)), 3u);
}

TEST_F(Dyn2Controller, UtilisationExactlyAtHighDoesNotGrow) {
  EXPECT_EQ(step(sig(0, cfg.util_hi_pct)), 2u);
}

TEST_F(Dyn2Controller, AHugeDelayStopsAtTheCap) {
  EXPECT_EQ(step(sig(UINT64_MAX, 100)), kCap);
  EXPECT_EQ(step(sig(UINT64_MAX, 100)), kCap);
}

TEST_F(Dyn2Controller, GrowingResetsTheCalmCount) {
  for (u32 i = 0; i + 1 < cfg.calm_periods; i++) step(calm());
  ASSERT_EQ(c.calm, cfg.calm_periods - 1);
  step(sig(cfg.delay_hi_ns + 1, 10));
  EXPECT_EQ(c.calm, 0u);
}

// ---- shrinking ------------------------------------------------------------------------------

TEST_F(Dyn2Controller, ShrinksOnlyAfterCalmPeriodsInARow) {
  for (u32 i = 0; i + 1 < cfg.calm_periods; i++) EXPECT_EQ(step(calm()), 2u) << "period " << i;
  EXPECT_EQ(step(calm()), 1u);
  EXPECT_EQ(c.calm, 0u);
}

TEST_F(Dyn2Controller, ShrinksOneCoreAtATime) {
  c.n = kCap;
  u32 steps = 0;
  while (c.n > kFloor && steps < 10000) {
    u32 before = c.n;
    step(calm());
    EXPECT_GE(c.n + 1, before);  // never more than one core per period
    steps++;
  }
  EXPECT_EQ(c.n, kFloor);
  EXPECT_EQ(steps, (kCap - kFloor) * cfg.calm_periods);
}

TEST_F(Dyn2Controller, NeverBelowTheFloor) {
  c.n = kFloor;
  for (u32 i = 0; i < 3 * cfg.calm_periods; i++) EXPECT_EQ(step(calm()), kFloor);
}

TEST_F(Dyn2Controller, ABandPeriodResetsTheCalmCount) {
  for (u32 i = 0; i + 1 < cfg.calm_periods; i++) step(calm());
  step(band());
  EXPECT_EQ(c.calm, 0u);
  for (u32 i = 0; i + 1 < cfg.calm_periods; i++) EXPECT_EQ(step(calm()), 2u);
  EXPECT_EQ(step(calm()), 1u);
}

TEST_F(Dyn2Controller, InTheBandItHolds) {
  for (int i = 0; i < 500; i++) EXPECT_EQ(step(band()), 2u);
}

TEST_F(Dyn2Controller, LowDelayButBusyCoresIsNotCalm) {
  for (u32 i = 0; i < 3 * cfg.calm_periods; i++)
    EXPECT_EQ(step(sig(0, cfg.util_lo_pct)), 2u);  // util not BELOW util_lo
}

TEST_F(Dyn2Controller, IdleCoresButSomeQueueingIsNotCalm) {
  for (u32 i = 0; i < 3 * cfg.calm_periods; i++)
    EXPECT_EQ(step(sig(cfg.delay_lo_ns, 0)), 2u);  // delay not BELOW delay_lo
}

// ---- p99 safety net -------------------------------------------------------------------------

TEST_F(Dyn2Controller, P99AtTheSloTakesEveryCore) {
  EXPECT_EQ(step(sig(0, 0, 1000, 1000)), kCap);
  EXPECT_EQ(c.calm, 0u);
}

TEST_F(Dyn2Controller, P99AboveEightyPercentBlocksShrinking) {
  for (u32 i = 0; i < 3 * cfg.calm_periods; i++)
    EXPECT_EQ(step(sig(0, 0, 800, 1000)), 2u);
}

TEST_F(Dyn2Controller, P99JustBelowEightyPercentLetsItShrink) {
  for (u32 i = 0; i < cfg.calm_periods; i++) step(sig(0, 0, 799, 1000));
  EXPECT_EQ(c.n, 1u);
}

TEST_F(Dyn2Controller, NoSampleOrNoSloMeansNoGuard) {
  EXPECT_EQ(step(sig(0, 0, 5000, 0)), 2u);  // slo unknown: no jump to cap
  EXPECT_EQ(step(sig(0, 0, 0, 1000)), 2u);  // no sample yet
}

TEST_F(Dyn2Controller, TheGuardDoesNotOverflowOnLargeValues) {
  EXPECT_EQ(step(sig(0, 0, UINT32_MAX - 1, UINT32_MAX)), 2u);  // just under 100%: no jump
  for (u32 i = 0; i < 3 * cfg.calm_periods; i++) step(sig(0, 0, UINT32_MAX - 1, UINT32_MAX));
  EXPECT_EQ(c.n, 2u);  // but >= 80%: still no shrink
}

// ---- bounds ---------------------------------------------------------------------------------

TEST_F(Dyn2Controller, AnOutOfRangeCurrentValueIsClampedFirst) {
  c.n = 0;
  EXPECT_EQ(step(band()), kFloor);
  c.n = 100;
  EXPECT_EQ(step(band()), kCap);
}

TEST_F(Dyn2Controller, ASingleCoreTestSetStaysAtOne) {
  dyn2_ctrl_cfg_default(&cfg, 1, 1);
  c.n = 1;
  EXPECT_EQ(step(sig(UINT64_MAX, 100)), 1u);
  for (u32 i = 0; i < 3 * cfg.calm_periods; i++) EXPECT_EQ(step(calm()), 1u);
}

// ---- window -> signal ------------------------------------------------------------------------

TEST(Dyn2SignalFromWindow, AverageDelayIsTheSumOverTheCount) {
  dyn2_signal s{};
  dyn2_signal_from_window(&s, 300000, 3, 0, 2, DYN2_PERIOD_NS, 0, 0);
  EXPECT_EQ(s.delay_avg_ns, 100000u);
}

TEST(Dyn2SignalFromWindow, NoWakeupsMeansNoDelay) {
  dyn2_signal s{};
  dyn2_signal_from_window(&s, 0, 0, 0, 2, DYN2_PERIOD_NS, 0, 0);
  EXPECT_EQ(s.delay_avg_ns, 0u);
  EXPECT_EQ(s.util_pct, 0u);
}

TEST(Dyn2SignalFromWindow, UtilisationIsBusyTimeOverEveryOwnedCore) {
  dyn2_signal s{};
  dyn2_signal_from_window(&s, 0, 0, 1000000, 4, 1000000, 0, 0);  // one core's worth on 4 cores
  EXPECT_EQ(s.util_pct, 25u);
  dyn2_signal_from_window(&s, 0, 0, 3000000, 4, 1000000, 0, 0);
  EXPECT_EQ(s.util_pct, 75u);
}

TEST(Dyn2SignalFromWindow, UtilisationIsCappedAtOneHundred) {
  dyn2_signal s{};
  // busy time can exceed n * period: a task that ran across the window boundary is counted when it stops
  dyn2_signal_from_window(&s, 0, 0, 9000000, 2, 1000000, 0, 0);
  EXPECT_EQ(s.util_pct, 100u);
}

TEST(Dyn2SignalFromWindow, NoCoresOrNoPeriodMeansNoUtilisation) {
  dyn2_signal s{};
  dyn2_signal_from_window(&s, 0, 0, 5000, 0, 1000000, 0, 0);
  EXPECT_EQ(s.util_pct, 0u);
  dyn2_signal_from_window(&s, 0, 0, 5000, 2, 0, 0, 0);
  EXPECT_EQ(s.util_pct, 0u);
}

TEST(Dyn2SignalFromWindow, TheMemtierSampleIsPassedThrough) {
  dyn2_signal s{};
  dyn2_signal_from_window(&s, 0, 0, 0, 1, DYN2_PERIOD_NS, 850, 1000);
  EXPECT_EQ(s.p99_us, 850u);
  EXPECT_EQ(s.slo_us, 1000u);
}

TEST(Dyn2SignalFromWindow, LargeSumsDoNotOverflow) {
  dyn2_signal s{};
  dyn2_signal_from_window(&s, UINT64_MAX, 1, UINT64_MAX / 200, 64, 1000000, 0, 0);
  EXPECT_EQ(s.delay_avg_ns, UINT64_MAX);
  EXPECT_EQ(s.util_pct, 100u);
}

// ---- lending idle cores (step 4) --------------------------------------------------------------

TEST_F(Dyn2Controller, LendsWhenMemcachedIsComfortable) {
  dyn2_signal quiet = calm(), middle = band();
  EXPECT_TRUE(dyn2_lend_ok(&quiet, &cfg, 1));
  EXPECT_TRUE(dyn2_lend_ok(&middle, &cfg, 1));
}

TEST_F(Dyn2Controller, NeverLendsWhenBorrowingIsOff) {
  dyn2_signal s = calm();
  EXPECT_FALSE(dyn2_lend_ok(&s, &cfg, 0));
}

TEST_F(Dyn2Controller, StopsLendingWhenMemcachedQueues) {
  dyn2_signal s = sig(cfg.delay_hi_ns + 1, 10);
  EXPECT_FALSE(dyn2_lend_ok(&s, &cfg, 1));
  s = sig(cfg.delay_hi_ns, 10);  // exactly at the threshold still lends, as it does not grow either
  EXPECT_TRUE(dyn2_lend_ok(&s, &cfg, 1));
}

TEST_F(Dyn2Controller, StopsLendingWhenMemcachedCoresAreBusy) {
  dyn2_signal s = sig(0, cfg.util_hi_pct + 1);
  EXPECT_FALSE(dyn2_lend_ok(&s, &cfg, 1));
}

TEST_F(Dyn2Controller, StopsLendingWhenP99NearsTheSlo) {
  dyn2_signal s = sig(0, 0, 800, 1000);
  EXPECT_FALSE(dyn2_lend_ok(&s, &cfg, 1));
  s = sig(0, 0, 799, 1000);
  EXPECT_TRUE(dyn2_lend_ok(&s, &cfg, 1));
}

TEST_F(Dyn2Controller, LendingAndGrowingNeverHappenInTheSamePeriodForQueueing) {
  // whenever queueing makes the controller grow, it also stops lending
  for (u64 delay = 0; delay < 4 * cfg.delay_hi_ns; delay += 997) {
    dyn2_signal s = sig(delay, 10);
    dyn2_ctrl before = c;
    u32 next = dyn2_ctrl_step(&c, &cfg, &s);
    if (next > dyn2_clamp(before.n, &cfg)) { EXPECT_FALSE(dyn2_lend_ok(&s, &cfg, 1)) << delay; }
    c = before;
  }
}

// ---- property: random signals --------------------------------------------------------------

class Dyn2ControllerProperty : public ::testing::TestWithParam<uint64_t> {};

TEST_P(Dyn2ControllerProperty, RandomSignalsKeepTheInvariants) {
  uint64_t x = GetParam();
  auto rnd = [&x](uint64_t bound) {
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    return bound ? x % bound : 0;
  };
  for (u32 cap = 1; cap <= 16; cap++) {
    dyn2_ctrl_cfg cfg{};
    dyn2_ctrl_cfg_default(&cfg, (u32)rnd(cap) + 1, cap);
    dyn2_ctrl c{(u32)rnd(cap) + 1, 0};
    for (int i = 0; i < 2000; i++) {
      dyn2_signal s{rnd(4 * cfg.delay_hi_ns), (u32)rnd(101), (u32)rnd(2000), rnd(4) ? 1000u : 0u};
      u32 before = dyn2_clamp(c.n, &cfg);
      u32 after = dyn2_ctrl_step(&c, &cfg, &s);
      ASSERT_GE(after, cfg.floor);
      ASSERT_LE(after, cfg.cap);
      ASSERT_EQ(after, c.n);
      if (after < before) {
        ASSERT_EQ(before - after, 1u) << "shrank by more than one core";
        ASSERT_LT(s.delay_avg_ns, cfg.delay_lo_ns) << "shrank while memcached was queueing";
        ASSERT_LT(s.util_pct, cfg.util_lo_pct) << "shrank while memcached was busy";
      }
      if (s.delay_avg_ns > cfg.delay_hi_ns) { ASSERT_GE(after, before) << "shrank under queueing"; }
      if (s.slo_us && s.p99_us >= s.slo_us) { ASSERT_EQ(after, cfg.cap); }
    }
  }
}

INSTANTIATE_TEST_SUITE_P(Seeds, Dyn2ControllerProperty,
                         ::testing::Values(0x9E3779B97F4A7C15ull, 0xD1B54A32D192ED03ull,
                                           0x8CB92BA72F3D8DD7ull, 0xA0761D6478BD642Full));

}  // namespace