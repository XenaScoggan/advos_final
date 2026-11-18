// Design-independent contract of an SLO-aware scheduler, checked LIVE on the real kernel.
// Every scheduler that supplies scheduler/<name>/tests/slo_traits.h runs it. The tests only use what
// the experiments themselves rely on: tasks named like the workloads, and (dynamic schedulers) the
// "-f feedback" input and the "slo_cpus= slo_limit=" report line that the plot scripts parse.
//
//   LIVE_BASELINE=1      control run on the kernel's own scheduler (nothing is attached). It shows
//                        what the tests measure, and what a non-partitioning scheduler looks like.
//   LIVE_LC_P99_US=N     wake-up latency budget of the SLO task in microseconds (default 2000)
#include <gtest/gtest.h>
#include <algorithm>
#include <iostream>
#include <memory>
#include "live_support.h"
#include "slo_traits_default.h"
#include "slo_traits.h"       // scheduler/<name>/tests/slo_traits.h: defines `struct Traits`

#ifndef SCHEDULER_DIR
#define SCHEDULER_DIR ""
#endif

namespace {
    unsigned env_unsigned(const char *name, unsigned dflt) {
      const char *v = std::getenv(name);
      return v ? static_cast<unsigned>(std::strtoul(v, nullptr, 10)) : dflt;
    }
}  // namespace

class SloLive : public ::testing::Test {
 protected:
  void SetUp() override {
    baseline_ = std::getenv("LIVE_BASELINE") != nullptr;
    if (!baseline_) {
      REQUIRE_SCHED_EXT();
      bin_ = live::find_scheduler_binary(SCHEDULER_DIR);
      if (bin_.empty()) GTEST_SKIP() << "no built loader: run `make -C " SCHEDULER_DIR "`";
    }
    ncpu_ = live::nr_online_cpus();
    if (ncpu_ < 2) GTEST_SKIP() << "needs at least 2 online CPUs";
    if (Traits::side_cgroup()) {
      side_cg_ = std::make_unique<live::Cgroup>(Traits::side_cgroup());
      if (!side_cg_->create()) GTEST_SKIP() << "cannot create " << Traits::side_cgroup();
    }
  }
  void TearDown() override { workers_.kill_all(); }     // before the scheduler and the cgroup go away

  bool start_scheduler(std::vector<std::string> extra = {}) {
    if (baseline_) return true;
    auto args = Traits::loader_args();
    args.insert(args.end(), extra.begin(), extra.end());
    sched_ = std::make_unique<live::Scheduler>(bin_, args);
    if (sched_->start()) return true;
    ADD_FAILURE() << sched_->reason();
    return false;
  }
  void spawn_side(unsigned n) {
    for (unsigned i = 0; i < n; i++) ASSERT_GT(workers_.spawn_named(Traits::side_comm(), side_cg_.get()), 0);
  }
  static uint32_t p99(const live::LatencyProbe &p) { return live::LatencyProbe::percentile(p.samples_us(), 99); }

  bool baseline_ = false;
  unsigned ncpu_ = 0;
  std::string bin_;
  std::unique_ptr<live::Cgroup> side_cg_;
  std::unique_ptr<live::Scheduler> sched_;
  live::Workers workers_;
};

// ------------------------------------------------------------------ priority and isolation
TEST_F(SloLive, SloTaskKeepsLowWakeUpLatencyWhileSideLoadSaturatesTheMachine) {
  ASSERT_TRUE(start_scheduler());
  spawn_side(ncpu_);                                              // every CPU has a side-load task
  live::LatencyProbe lc(Traits::slo_comm());
  ASSERT_TRUE(lc.start());                                        // SLO class = not in the side cgroup
  live::sleep_ms(500);
  lc.discard_samples();
  live::sleep_ms(3000);
  lc.stop();
  ASSERT_GT(lc.count(), 500u) << "the SLO task barely ran: it is being starved";
  const unsigned budget = env_unsigned("LIVE_LC_P99_US", 2000);
  std::cout << "[ slo     ] wake-up latency p50=" << live::LatencyProbe::percentile(lc.samples_us(), 50)
            << "us p99=" << p99(lc) << "us budget=" << budget << "us samples=" << lc.count() << "\n";
  EXPECT_LE(p99(lc), budget);
}

TEST_F(SloLive, OtherTasksKeepRunningWhileSideLoadSaturatesTheMachine) {
  ASSERT_TRUE(start_scheduler());
  spawn_side(ncpu_);
  live::LatencyProbe other(Traits::other_comm());                 // ssh, perf, mpstat, the loader...
  ASSERT_TRUE(other.start());
  live::sleep_ms(500);
  other.discard_samples();
  live::sleep_ms(2000);
  other.stop();
  EXPECT_GT(other.count(), 100u) << "monitoring-like tasks are starved by the side load";
  EXPECT_LE(p99(other), 100000u) << "p99 wake-up latency of an unclassified task above 100 ms";
}

TEST_F(SloLive, SideLoadKeepsMakingProgressNextToAnActiveSloTask) {
  ASSERT_TRUE(start_scheduler());
  spawn_side(ncpu_);
  live::LatencyProbe lc(Traits::slo_comm());
  ASSERT_TRUE(lc.start());
  live::sleep_ms(500);
  uint64_t before = 0, after = 0;
  for (pid_t p : workers_.pids()) before += live::runtime_ns(p);
  live::sleep_ms(2000);
  for (pid_t p : workers_.pids()) after += live::runtime_ns(p);
  lc.stop();
  const double cores = static_cast<double>(after - before) / 2e9;
  std::cout << "[ side    ] side load used " << cores << " CPUs of " << ncpu_ << "\n";
  EXPECT_GE(cores, 0.9) << "the side load is starved (less than one CPU)";
}

TEST_F(SloLive, SloAndSideLoadNeverShareACore) {
  if (!Traits::partitions_cores) GTEST_SKIP() << "this scheduler does not partition cores";
  ASSERT_TRUE(start_scheduler());
  spawn_side(ncpu_);
  live::LatencyProbe lc(Traits::slo_comm());
  ASSERT_TRUE(lc.start());
  live::sleep_ms(1000);                                            // settle
  std::vector<pid_t> pids = workers_.pids();
  pids.push_back(lc.pid());
  auto seen = live::sample_cpus(pids, 2000);
  std::set<int> slo_cpus, side_cpus;                              // CPUs each class was seen on
  for (pid_t p : pids) {
    auto it = seen.find(p);
    if (it == seen.end()) continue;
    (p == lc.pid() ? slo_cpus : side_cpus).insert(it->second.begin(), it->second.end());
  }
  lc.stop();
  ASSERT_FALSE(slo_cpus.empty());
  for (int cpu : slo_cpus)
    EXPECT_EQ(side_cpus.count(cpu), 0u) << "CPU " << cpu << " ran both the SLO task and a side-load task";
}

// ------------------------------------------------------------------ dynamic schedulers: the feedback loop
// Protocol (experiments/slo-aware/runner/memtier.py -> loader "-f FILE"): the file holds one line
// "seq p99_us slo_us". The loader reports "slo_cpus=<csv|-> slo_limit=<n>" every second.
class SloController : public ::testing::Test {
 protected:
  static constexpr unsigned kSloUs = 1000;
  void SetUp() override {
    if (!Traits::dynamic) GTEST_SKIP() << "not a dynamic scheduler (no -f feedback loop)";
    REQUIRE_SCHED_EXT();
    bin_ = live::find_scheduler_binary(SCHEDULER_DIR);
    if (bin_.empty()) GTEST_SKIP() << "no built loader: run `make -C " SCHEDULER_DIR "`";
    cap_ = live::nr_online_cpus();
    if (cap_ < 2) GTEST_SKIP() << "needs at least 2 online CPUs";
    char tmpl[] = "/tmp/slo-feedback-XXXXXX";
    dir_ = mkdtemp(tmpl);
    feedback_ = dir_ + "/slo-feedback";
    auto args = Traits::loader_args();
    args.insert(args.end(), {"-f", feedback_});
    sched_ = std::make_unique<live::Scheduler>(bin_, args);
    ASSERT_TRUE(sched_->start()) << sched_->reason();
    ASSERT_TRUE(wait_reports(1, 5.0)) << "no 'slo_limit=' report line from the loader:\n" << sched_->log_tail();
    initial_ = limits().back();
  }
  std::vector<long> limits() const {
    std::vector<long> v;
    for (auto &r : live::reports_with(sched_->log(), "slo_limit")) v.push_back(std::atol(r.at("slo_limit").c_str()));
    return v;
  }
  size_t report_count() const { return live::reports_with(sched_->log(), "slo_limit").size(); }
  bool wait_reports(size_t more, double timeout_s) {                // the loader prints one per second
    size_t target = report_count() + more;
    auto deadline = live::in_seconds(timeout_s);
    while (live::Clock::now() < deadline) { if (report_count() >= target) return true; live::sleep_ms(50); }
    return report_count() >= target;
  }
  // Publish one new sample per loop (a new seq each time) until `stop(limit)` or the deadline.
  std::vector<long> drive(unsigned p99_us, long stop_at, unsigned max_steps) {
    std::vector<long> seen{initial_};
    for (unsigned i = 0; i < max_steps; i++) {
      EXPECT_TRUE(live::write_feedback(feedback_, ++seq_, p99_us, kSloUs));
      EXPECT_TRUE(wait_reports(1, 4.0));
      seen.push_back(limits().back());
      if (seen.back() == stop_at) break;
    }
    return seen;
  }
  void expect_cpus_match_limit() {
    auto reps = live::reports_with(sched_->log(), "slo_limit");
    for (auto &r : reps) {
      if (!r.count("slo_cpus")) continue;
      EXPECT_EQ(static_cast<long>(live::count_cpu_csv(r.at("slo_cpus"))), std::atol(r.at("slo_limit").c_str()))
          << "slo_cpus=" << r.at("slo_cpus") << " slo_limit=" << r.at("slo_limit");
    }
  }
  std::string bin_, dir_, feedback_;
  unsigned cap_ = 0, seq_ = 0;
  long initial_ = 0;
  std::unique_ptr<live::Scheduler> sched_;
};

TEST_F(SloController, SustainedSloViolationGrowsTheSloSetUpToTheCap) {
  auto seen = drive(2 * kSloUs, static_cast<long>(cap_), cap_ + 3);
  EXPECT_EQ(seen.back(), static_cast<long>(cap_)) << "never reached every online CPU";
  EXPECT_TRUE(std::is_sorted(seen.begin(), seen.end())) << "the SLO set shrank while the SLO was violated";
  EXPECT_LE(*std::max_element(seen.begin(), seen.end()), static_cast<long>(cap_));
  expect_cpus_match_limit();
}

TEST_F(SloController, SustainedSlackShrinksTheSloSetButKeepsAtLeastOneCore) {
  auto seen = drive(kSloUs / 10, 1, cap_ + 3);
  EXPECT_EQ(seen.back(), 1) << "never shrank to the floor";
  EXPECT_TRUE(std::is_sorted(seen.rbegin(), seen.rend())) << "the SLO set grew while there was plenty of slack";
  EXPECT_GE(*std::min_element(seen.begin(), seen.end()), 1) << "the SLO class lost every core";
  expect_cpus_match_limit();
}

TEST_F(SloController, ASampleIsAppliedOnlyOnce) {
  ASSERT_TRUE(live::write_feedback(feedback_, ++seq_, 2 * kSloUs, kSloUs));
  ASSERT_TRUE(wait_reports(2, 6.0));
  const long after_first = limits().back();
  EXPECT_GT(after_first, initial_) << "a violating sample must grow the SLO set";
  ASSERT_TRUE(wait_reports(4, 8.0));                              // same file, same seq, four more polls
  EXPECT_EQ(limits().back(), after_first) << "the same sample was applied again";
}

TEST_F(SloController, UnusableSamplesAreIgnored) {
  ASSERT_TRUE(live::write_feedback(feedback_, 0, 9 * kSloUs, kSloUs));    // seq 0: "no sample yet"
  ASSERT_TRUE(wait_reports(3, 6.0));
  ASSERT_TRUE(live::write_feedback(feedback_, 5, 9 * kSloUs, 0));         // unknown SLO
  ASSERT_TRUE(wait_reports(3, 6.0));
  for (long l : limits()) EXPECT_EQ(l, initial_) << "an unusable sample changed the SLO set";
}