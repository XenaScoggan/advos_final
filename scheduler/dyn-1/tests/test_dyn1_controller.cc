// dyn-1's core controller (read_feedback() in scx_dyn1.c), rule by rule from scheduler/dyn-1/README.md.
// Called every 100 ms by the loop; a new memtier line (new `seq`) is a new p99 sample, an old one is
// re-evaluated. Unless stated, tests use an 8-core test set: floor 2 (a quarter), half 4, cap 8, SLO 1000 us.
#include <random>
#include "dyn1_loader_fixture.h"

using Limits = std::vector<unsigned>;
static std::string str(const Limits &v) { std::string s; for (unsigned x : v) s += std::to_string(x) + " "; return s; }

class Dyn1Controller : public Dyn1Loader { protected: void SetUp() override { Dyn1Loader::SetUp(); start(8); } };

// ---------------------------------------------------------------------- usable input
TEST_F(Dyn1Controller, WithoutAFeedbackFileNothingChanges) {
  tick(5);
  EXPECT_EQ(limit(), 2u);
  EXPECT_EQ(seam_limit_writes(), baseline_limit_writes_) << "nothing to decide, nothing written";
}

TEST_F(Dyn1Controller, UnusableLinesAreIgnoredEntirely) {
  for (const char *line : {"0 900 1000\n",   // seq 0 = no sample yet
                           "5 900 0\n",      // unknown SLO
                           "garbage\n", "", "7 900\n"}) {
    live::write_file(feedback_, line);
    tick(3);
  }
  EXPECT_EQ(limit(), 2u);
  EXPECT_EQ(state().feedback_seq, 0u) << "an unusable line must not be recorded as a sample";
  EXPECT_EQ(seam_limit_writes(), baseline_limit_writes_);
}

// ---------------------------------------------------------------------- rule 1: the floor
TEST_F(Dyn1Controller, MemcachedNeverDropsBelowAQuarterOfTheTestSet) {
  feed(1, 10);                                          // p99 = 1 % of the SLO
  EXPECT_EQ(ticks(30), Limits(30, 2u));
  fill_to_cap();
  feed(2000, 10);
  use_idle(100);
  Limits seen = watch_sheds();
  ASSERT_FALSE(seen.empty()) << str(seen);
  EXPECT_EQ(seen.back(), 2u) << str(seen);
  EXPECT_GE(*std::min_element(seen.begin(), seen.end()), 2u);
}

// ---------------------------------------------------------------------- rule 2: half the test set
TEST_F(Dyn1Controller, P99AtHalfTheSloJumpsStraightToHalfTheTestSet) {
  feed(1, 500);
  tick();
  EXPECT_EQ(limit(), 4u) << "2 -> 4 in a single tick, not one core at a time";
}

TEST_F(Dyn1Controller, BetweenHalfAndEightyPercentItHoldsAtHalf) {
  feed(1, 500);
  EXPECT_EQ(ticks(10), Limits(10, 4u)) << "50 % <= p99 < 80 %: neither grows nor sheds below half";
}

TEST_F(Dyn1Controller, JustBelowHalfTheSloTheJumpDoesNotHappen) {
  feed(1, 499);
  tick();
  EXPECT_EQ(limit(), 2u);
}

// ---------------------------------------------------------------------- rule 3: the rise over 1 second
TEST_F(Dyn1Controller, EveryTenPercentOfSloRiseInOneSecondAddsOneCore) {
  feed(1, 100); tick();                                 // no earlier sample yet
  ASSERT_EQ(limit(), 2u);
  feed(2, 300);                                         // rose by 200 = 20 % of the SLO -> +2
  tick();
  EXPECT_EQ(limit(), 4u);
  EXPECT_EQ(state().window[0], 300u);
}

TEST_F(Dyn1Controller, ARiseSmallerThanTenPercentAddsNothing) {
  feed(1, 100); tick();
  feed(2, 199);                                         // +99 us: integer division gives 0 cores
  tick();
  EXPECT_EQ(limit(), 2u);
}

TEST_F(Dyn1Controller, TheRiseIsMeasuredAgainstThePreviousSecond) {
  seam_reset();
  seam_set_online_file(online_.c_str());
  start(16);                                            // floor 4, half 8, cap 16
  feed(1, 100); tick();
  feed(2, 300); tick();                                 // vs 100: +200 -> +2, still under half
  ASSERT_EQ(limit(), 6u);
  feed(3, 600);                                         // vs 300: +300 -> 3 cores. vs 100 it would be 5.
  tick();
  EXPECT_EQ(limit(), 11u) << "p99 >= 50 % lifts to half (8), then + 3";
}

TEST_F(Dyn1Controller, TheFirstSampleHasNothingToCompare) {
  feed(1, 900);                                         // 90 % of the SLO, but no previous second
  tick();
  EXPECT_EQ(limit(), 5u) << "half (4) + the single core for p99 >= 80 %, not +9";
}

TEST_F(Dyn1Controller, ARepeatedSampleIsNotPushedIntoTheWindowAgain) {
  feed(1, 300);
  tick(6);
  EXPECT_EQ(state().window_len, 1u);
  EXPECT_EQ(state().feedback_seq, 1u);
}

// ---------------------------------------------------------------------- growth at 80 % and above
TEST_F(Dyn1Controller, EightyPercentOfSloAddsOneCorePerTickEvenWithoutANewSample) {
  feed(1, 800);                                         // the same line, re-read every 100 ms
  EXPECT_EQ(ticks(6), (Limits{5, 6, 7, 8, 8, 8})) << "half (4) + 1, then +1 per tick, stopping at the cap";
}

TEST_F(Dyn1Controller, JustBelowEightyPercentDoesNotGrow) {
  feed(1, 799);
  EXPECT_EQ(ticks(5), Limits(5, 4u)) << "only the jump to half";
}

TEST_F(Dyn1Controller, ALargeRiseNeverExceedsTheTestSet) {
  feed(1, 100); tick();
  feed(2, 5 * kSlo);                                    // +49 cores worth of rise
  tick();
  EXPECT_EQ(limit(), 8u);
  EXPECT_EQ(seam_limit_map(), 8u);
}

// ---------------------------------------------------------------------- shedding
TEST_F(Dyn1Controller, BetweenHalfAndSixtyPercentItShedsButNotThroughHalf) {
  fill_to_cap();
  feed(2000, 550);                                      // 50 % <= p99 < 60 %
  use_idle(100);
  EXPECT_EQ(watch_sheds(), (Limits{7, 6, 5, 4}));
}

TEST_F(Dyn1Controller, BelowHalfTheSloItShedsAllTheWayToTheFloor) {
  fill_to_cap();
  feed(2000, 400);
  use_idle(100);
  EXPECT_EQ(watch_sheds(), (Limits{7, 6, 5, 4, 3, 2}));
}

TEST_F(Dyn1Controller, BetweenSixtyAndEightyPercentItHolds) {
  fill_to_cap();
  feed(2000, 600);                                      // exactly 60 %: not "below 60 %"
  EXPECT_EQ(ticks(10), Limits(10, 8u));
  feed(2001, 799);
  EXPECT_EQ(ticks(10), Limits(10, 8u));
}

// The same sample keeps being read. A core granted for a rise is shed back, one core per cooldown,
// while p99 stays under 60 % and the memcached cores are idle.
TEST_F(Dyn1Controller, ACoreGrantedForARiseIsShedAgainWhileP99StaysUnderSixtyPercent) {
  feed(1, 100); tick();
  feed(2, 300); tick();
  ASSERT_EQ(limit(), 4u);
  use_idle(100);
  EXPECT_EQ(watch_sheds(), (Limits{3, 2}));
}

// ---------------------------------------------------------------------- a sample keeps acting
TEST_F(Dyn1Controller, ANewSampleReplacesTheDecisionOfTheOldOne) {
  feed(1, 900);
  EXPECT_EQ(ticks(2), (Limits{5, 6}));
  feed(2, 100);                                         // latency recovered
  use_idle(100);
  EXPECT_EQ(watch_sheds(), (Limits{5, 4, 3, 2}));
}

// ---------------------------------------------------------------------- idle headroom, with the cooldown
TEST_F(Dyn1Controller, BusyCoresDoNotShedHoweverLongThePlateau) {
  fill_to_cap();
  feed(2000, 100);
  use_idle(0);
  tick(700);
  EXPECT_EQ(limit(), 8u);
}

TEST_F(Dyn1Controller, JustUnderTheIdleThresholdDoesNotShed) {
  fill_to_cap();
  feed(2000, 100);
  use_idle(47);                                         // 8 cores at 60% cap need >= 47.5%
  tick(700);
  EXPECT_EQ(limit(), 8u);
}

TEST_F(Dyn1Controller, JustOverTheIdleThresholdShedsOneThenHolds) {
  fill_to_cap();
  feed(2000, 100);
  use_idle(48);                                         // enough at 8 cores, not at 7 (needs 48.6%)
  EXPECT_EQ(watch_sheds(), (Limits{7}));
}

TEST_F(Dyn1Controller, ShedsOnlyWhileTheCoresLeftBehindStayUnderTheCap) {
  fill_to_cap();
  feed(2000, 100);
  use_idle_for([](unsigned cores) { return cores >= 6 ? 55 : 50; });
  EXPECT_EQ(watch_sheds(), (Limits{7, 6, 5})) << "55% idle sheds 8->5; 50% idle at 5 cores holds (needs 52%)";
}

TEST_F(Dyn1Controller, BusyCoresGrowOnePerWindowWhileP99StaysFlat) {
  feed(1, 200);                                         // under every p99 growth rule
  tick();
  ASSERT_EQ(limit(), 2u);
  use_idle(0);
  unsigned prev = limit();
  int since = 0, gaps = 0;
  for (int i = 0; i < 800 && gaps < 2; i++) {
    tick();
    since++;
    if (limit() == prev)
      continue;
    EXPECT_EQ(limit() - prev, 1u);
    EXPECT_GE(since, 300) << "the window is 3000 ms and a tick is 10 ms";
    EXPECT_LE(since, 305) << "plus the baseline read after the previous add";
    since = 0;
    prev = limit();
    gaps++;
  }
  EXPECT_EQ(gaps, 2);
  EXPECT_EQ(limit(), 4u);
}

TEST_F(Dyn1Controller, AtTheUtilCapAFlatP99DoesNotGrow) {
  feed(1, 200);
  tick();
  use_idle(20);                                         // 80% busy: the cap, not over it
  tick(700);
  EXPECT_EQ(limit(), 2u);
}

TEST_F(Dyn1Controller, JustOverTheUtilCapGrowsOneCore) {
  feed(1, 200);
  tick();
  use_idle(19);                                         // 81% busy
  int grew_at = -1;
  unsigned prev = limit();
  for (int i = 0; i < 400; i++) {
    tick();
    if (limit() == prev)
      continue;
    EXPECT_EQ(grew_at, -1);
    EXPECT_EQ(limit(), 3u);
    grew_at = i;
    prev = limit();
  }
  EXPECT_GE(grew_at, 299);
  EXPECT_LE(grew_at, 304);
}

TEST_F(Dyn1Controller, AShortIdleDoesNotShed) {
  fill_to_cap();
  feed(2000, 100);
  use_idle(100);
  tick(350);                                            // window fills and arms the cooldown
  EXPECT_EQ(limit(), 8u);
  use_idle(0);                                          // the gap ends before the cooldown does
  tick(350);
  EXPECT_EQ(limit(), 8u);
}

TEST_F(Dyn1Controller, CooldownSpacesShedsEvenWhenIdleWouldAllowEveryTick) {
  fill_to_cap();
  feed(2000, 100);
  use_idle(100);
  unsigned prev = limit();
  int since = 0, gaps = 0;
  for (int i = 0; i < 1500 && gaps < 2; i++) {
    tick();
    since++;
    if (limit() == prev)
      continue;
    EXPECT_EQ(prev - limit(), 1u);
    EXPECT_GE(since, 600) << "300 ticks to fill the idle window, then the 3000 ms cooldown";
    EXPECT_LE(since, 605) << "plus the baseline read after the previous shed";
    since = 0;
    prev = limit();
    gaps++;
  }
  EXPECT_EQ(gaps, 2);
}

// ---------------------------------------------------------------------- what the BPF side reads
TEST_F(Dyn1Controller, TheLimitMapAlwaysHoldsTheCurrentLimit) {
  feed(1, 900);
  for (int i = 0; i < 6; i++) { tick(); ASSERT_EQ(seam_limit_map(), limit()); }
  EXPECT_EQ(seam_limit_writes(), baseline_limit_writes_ + 6) << "one write per accepted tick";
}

// ---------------------------------------------------------------------- tiny test sets
class Dyn1Tiny : public Dyn1Loader, public ::testing::WithParamInterface<unsigned> {};
TEST_P(Dyn1Tiny, LimitStaysBetweenOneAndTheCoresForAnyFeedback) {
  const unsigned cores = GetParam();
  start(cores);
  EXPECT_GE(state().half, state().floor) << "half can never be below the floor";
  std::mt19937 rng(cores);
  for (unsigned seq = 1; seq <= 300; seq++) {
    feed(seq, rng() % (3 * kSlo));
    tick(1 + rng() % 3);
    ASSERT_GE(limit(), 1u);
    ASSERT_LE(limit(), cores);
  }
}
INSTANTIATE_TEST_SUITE_P(Cores, Dyn1Tiny, ::testing::Values(1u, 2u, 3u));

// ---------------------------------------------------------------------- invariants under any input
class Dyn1Property : public Dyn1Loader, public ::testing::WithParamInterface<unsigned> {};
TEST_P(Dyn1Property, RandomFeedbackKeepsTheReadmeInvariants) {
  const unsigned cores = GetParam();
  start(cores);
  const auto s0 = state();
  std::mt19937 rng(cores);
  unsigned seq = 0;
  for (int step = 0; step < 600; step++) {
    unsigned slo = 1 + rng() % 5000;
    unsigned p99 = rng() % 3 == 0 ? rng() % (slo * 3) : (rng() % 20) * slo / 10;
    if (rng() % 3 == 0 || seq == 0) seq++;              // sometimes a new sample, sometimes the same one
    feed(seq, p99, slo);
    tick();
    const auto s = state();
    const std::string why = "cores=" + std::to_string(cores) + " step=" + std::to_string(step) +
                            " p99=" + std::to_string(p99) + " slo=" + std::to_string(slo);
    ASSERT_GE(s.limit, s0.floor) << "below the quarter floor: " << why;
    ASSERT_LE(s.limit, s0.cap) << "above the test set: " << why;
    ASSERT_EQ(seam_limit_map(), s.limit) << why;
    if (s.feedback_p99_us >= s.feedback_slo_us / 2) {
      ASSERT_GE(s.limit, s0.half) << "p99 >= 50 % of the SLO but under half the test set: " << why;
    }
  }
}
INSTANTIATE_TEST_SUITE_P(Cores, Dyn1Property, ::testing::Values(4u, 8u, 12u, 16u, 64u));