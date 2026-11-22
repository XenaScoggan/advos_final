// dyn-2's core controller (read_feedback() in scx_dyn2.c), rule by rule from scheduler/dyn-2/README.md.
// Called every 100 ms by the loop; a new memtier line (new `seq`) is a new p99 sample, an old one is
// re-evaluated. Unless stated, tests use an 8-core test set: floor 2 (a quarter), half 4, cap 8, SLO 1000 us.
#include <random>
#include "dyn2_loader_fixture.h"

using Limits = std::vector<unsigned>;
static std::string str(const Limits &v) { std::string s; for (unsigned x : v) s += std::to_string(x) + " "; return s; }

// README "when can scheduler shed a core?": one core at a time, and only once the last core change is more
// than 3 s old. The loader runs every 100 ms (one tick of the seam's fake clock), so that is 30 ticks.
static constexpr unsigned kCooldownTicks = 30;

// `n` ticks that hold `value` until tick `first` (0-based), then shed one core every kCooldownTicks ticks,
// never below `low`.
static Limits shed_from(unsigned n, unsigned value, unsigned first, unsigned low) {
  Limits v;
  for (unsigned i = 0; i < n; i++) {
    if (i >= first && (i - first) % kCooldownTicks == 0 && value > low) value--;
    v.push_back(value);
  }
  return v;
}

// Same rule when the start of the cooldown depends on how the limit got where it is (e.g. fill_to_cap):
// never grows, sheds one core at a time, the first shed comes within one cooldown, the next ones exactly
// one cooldown apart, and it ends at `low` having shed every core in between.
static ::testing::AssertionResult sheds_with_cooldown(const Limits &v, unsigned from, unsigned low) {
  unsigned prev = from, last_change = 0, changes = 0;
  for (unsigned i = 0; i < v.size(); i++) {
    if (v[i] > prev) return ::testing::AssertionFailure() << "grew at tick " << i << ": " << str(v);
    if (v[i] < prev) {
      if (prev - v[i] != 1) return ::testing::AssertionFailure() << "shed several cores at tick " << i;
      if (changes == 0 && i >= kCooldownTicks)
        return ::testing::AssertionFailure() << "first shed only at tick " << i << ": " << str(v);
      if (changes > 0 && i - last_change != kCooldownTicks)
        return ::testing::AssertionFailure() << "sheds " << i - last_change << " ticks apart: " << str(v);
      last_change = i;
      changes++;
    }
    if (v[i] < low) return ::testing::AssertionFailure() << "went below " << low << ": " << str(v);
    prev = v[i];
  }
  if (v.empty() || v.back() != low || changes != from - low)
    return ::testing::AssertionFailure() << "did not end at " << low << ": " << str(v);
  return ::testing::AssertionSuccess();
}

class Dyn2LegacyController : public Dyn2Loader { protected: void SetUp() override { Dyn2Loader::SetUp(); start(8); } };

// ---------------------------------------------------------------------- usable input
TEST_F(Dyn2LegacyController, WithoutAFeedbackFileNothingChanges) {
  tick(5);
  EXPECT_EQ(limit(), 2u);
  EXPECT_EQ(seam_limit_writes(), baseline_limit_writes_) << "nothing to decide, nothing written";
}

TEST_F(Dyn2LegacyController, UnusableLinesAreIgnoredEntirely) {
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
TEST_F(Dyn2LegacyController, MemcachedNeverDropsBelowAQuarterOfTheTestSet) {
  feed(1, 10);                                          // p99 = 1 % of the SLO
  EXPECT_EQ(ticks(30), Limits(30, 2u));
  fill_to_cap();
  feed(2000, 10);
  Limits seen = ticks(7 * kCooldownTicks);
  EXPECT_TRUE(sheds_with_cooldown(seen, 8, 2));
}

// ---------------------------------------------------------------------- rule 2: half the test set
TEST_F(Dyn2LegacyController, P99AtHalfTheSloJumpsStraightToHalfTheTestSet) {
  feed(1, 500);
  tick();
  EXPECT_EQ(limit(), 4u) << "2 -> 4 in a single tick, not one core at a time";
}

TEST_F(Dyn2LegacyController, BetweenHalfAndEightyPercentItHoldsAtHalf) {
  feed(1, 500);
  EXPECT_EQ(ticks(10), Limits(10, 4u)) << "50 % <= p99 < 80 %: neither grows nor sheds below half";
}

TEST_F(Dyn2LegacyController, JustBelowHalfTheSloTheJumpDoesNotHappen) {
  feed(1, 499);
  tick();
  EXPECT_EQ(limit(), 2u);
}

// ---------------------------------------------------------------------- rule 3: the rise over 1 second
TEST_F(Dyn2LegacyController, EveryTenPercentOfSloRiseInOneSecondAddsOneCore) {
  feed(1, 100); tick();                                 // no earlier sample yet
  ASSERT_EQ(limit(), 2u);
  feed(2, 300);                                         // rose by 200 = 20 % of the SLO -> +2
  tick();
  EXPECT_EQ(limit(), 4u);
  EXPECT_EQ(state().window[0], 300u);
}

TEST_F(Dyn2LegacyController, ARiseSmallerThanTenPercentAddsNothing) {
  feed(1, 100); tick();
  feed(2, 199);                                         // +99 us: integer division gives 0 cores
  tick();
  EXPECT_EQ(limit(), 2u);
}

TEST_F(Dyn2LegacyController, TheRiseIsMeasuredAgainstThePreviousSecond) {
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

TEST_F(Dyn2LegacyController, TheFirstSampleHasNothingToCompare) {
  feed(1, 900);                                         // 90 % of the SLO, but no previous second
  tick();
  EXPECT_EQ(limit(), 5u) << "half (4) + the single core for p99 >= 80 %, not +9";
}

TEST_F(Dyn2LegacyController, ARepeatedSampleIsNotPushedIntoTheWindowAgain) {
  feed(1, 300);
  tick(6);
  EXPECT_EQ(state().window_len, 1u);
  EXPECT_EQ(state().feedback_seq, 1u);
}

// ---------------------------------------------------------------------- growth at 80 % and above
TEST_F(Dyn2LegacyController, EightyPercentOfSloAddsOneCorePerTickEvenWithoutANewSample) {
  feed(1, 800);                                         // the same line, re-read every 100 ms
  EXPECT_EQ(ticks(6), (Limits{5, 6, 7, 8, 8, 8})) << "half (4) + 1, then +1 per tick, stopping at the cap";
}

TEST_F(Dyn2LegacyController, JustBelowEightyPercentDoesNotGrow) {
  feed(1, 799);
  EXPECT_EQ(ticks(5), Limits(5, 4u)) << "only the jump to half";
}

TEST_F(Dyn2LegacyController, ALargeRiseNeverExceedsTheTestSet) {
  feed(1, 100); tick();
  feed(2, 5 * kSlo);                                    // +49 cores worth of rise
  tick();
  EXPECT_EQ(limit(), 8u);
  EXPECT_EQ(seam_limit_map(), 8u);
}

// ---------------------------------------------------------------------- shedding
TEST_F(Dyn2LegacyController, BetweenHalfAndSixtyPercentItShedsButNotThroughHalf) {
  fill_to_cap();
  feed(2000, 550);                                      // 50 % <= p99 < 60 %
  EXPECT_TRUE(sheds_with_cooldown(ticks(6 * kCooldownTicks), 8, 4));
}

TEST_F(Dyn2LegacyController, BelowHalfTheSloItShedsAllTheWayToTheFloor) {
  fill_to_cap();
  feed(2000, 400);
  EXPECT_TRUE(sheds_with_cooldown(ticks(8 * kCooldownTicks), 8, 2));
}

TEST_F(Dyn2LegacyController, BetweenSixtyAndEightyPercentItHolds) {
  fill_to_cap();
  feed(2000, 600);                                      // exactly 60 %: not "below 60 %"
  EXPECT_EQ(ticks(10), Limits(10, 8u));
  feed(2001, 799);
  EXPECT_EQ(ticks(10), Limits(10, 8u));
}

// The loop keeps evaluating the same sample, so cores granted for a rise are shed again while p99 stays
// under 60 %, one per cooldown. Growing counts as a change: the first shed waits a full cooldown after it.
TEST_F(Dyn2LegacyController, ACoreGrantedForARiseIsShedAgainWhileP99StaysUnderSixtyPercent) {
  feed(1, 100); tick();
  feed(2, 300); tick();                                 // +20 % of the SLO in a second: 2 -> 4
  ASSERT_EQ(limit(), 4u);
  Limits seen = ticks(3 * kCooldownTicks);
  EXPECT_EQ(seen, shed_from(3 * kCooldownTicks, 4, kCooldownTicks - 1, 2)) << str(seen);
}

// ---------------------------------------------------------------------- a sample keeps acting
TEST_F(Dyn2LegacyController, ANewSampleReplacesTheDecisionOfTheOldOne) {
  feed(1, 900);
  EXPECT_EQ(ticks(2), (Limits{5, 6}));
  feed(2, 100);                                         // latency recovered
  Limits seen = ticks(5 * kCooldownTicks);
  EXPECT_EQ(seen, shed_from(5 * kCooldownTicks, 6, kCooldownTicks - 1, 2)) << str(seen);
}

// ---------------------------------------------------------------------- what the BPF side reads
TEST_F(Dyn2LegacyController, TheLimitMapAlwaysHoldsTheCurrentLimit) {
  feed(1, 900);
  for (int i = 0; i < 6; i++) { tick(); ASSERT_EQ(seam_limit_map(), limit()); }
  EXPECT_EQ(seam_limit_writes(), baseline_limit_writes_ + 6) << "one write per accepted tick";
}

// ---------------------------------------------------------------------- tiny test sets
class Dyn2LegacyTiny : public Dyn2Loader, public ::testing::WithParamInterface<unsigned> {};
TEST_P(Dyn2LegacyTiny, LimitStaysBetweenOneAndTheCoresForAnyFeedback) {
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
INSTANTIATE_TEST_SUITE_P(Cores, Dyn2LegacyTiny, ::testing::Values(1u, 2u, 3u));

// ---------------------------------------------------------------------- invariants under any input
class Dyn2LegacyProperty : public Dyn2Loader, public ::testing::WithParamInterface<unsigned> {};
TEST_P(Dyn2LegacyProperty, RandomFeedbackKeepsTheReadmeInvariants) {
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
INSTANTIATE_TEST_SUITE_P(Cores, Dyn2LegacyProperty, ::testing::Values(4u, 8u, 12u, 16u, 64u));