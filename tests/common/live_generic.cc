// Live tests valid for ANY sched_ext scheduler, whatever its API or policy: they only need the
// userspace loader built under scheduler/<name>/build/ (e.g. `make -C scheduler/<name>`).
// Skipped (not failed) without root, without sched_ext, or without a built binary.
#include <gtest/gtest.h>
#include <algorithm>
#include <map>
#include <memory>
#include "live_support.h"

#ifndef SCHEDULER_DIR
#define SCHEDULER_DIR ""
#endif

class LiveScheduler : public ::testing::Test {
 protected:
  void SetUp() override {
    REQUIRE_SCHED_EXT();
    bin_ = live::find_scheduler_binary(SCHEDULER_DIR);
    if (bin_.empty())
      GTEST_SKIP() << "no built loader (scx_*) under " SCHEDULER_DIR "/build: run `make -C " SCHEDULER_DIR "`";
    sched_ = std::make_unique<live::Scheduler>(bin_);
  }
  std::string bin_;
  std::unique_ptr<live::Scheduler> sched_;
};

TEST_F(LiveScheduler, AttachesAndTheKernelReportsEnabled) {
  ASSERT_TRUE(sched_->start()) << sched_->reason();
  EXPECT_EQ(sched_->state(), "enabled");
  EXPECT_FALSE(sched_->ops().empty()) << "no ops name under /sys/kernel/sched_ext/root/ops";
  if (const char *want = std::getenv("SCHEDULER_OPS")) {
    EXPECT_EQ(sched_->ops(), want);
  }
}

TEST_F(LiveScheduler, StaysEnabledAndNoTaskStarvesWhenOversubscribed) {
  ASSERT_TRUE(sched_->start()) << sched_->reason();
  const unsigned ncpu = live::nr_possible_cpus();
  const unsigned n = std::min(64u, 2 * ncpu);
  live::Workers w;
  for (unsigned i = 0; i < n; i++) ASSERT_GT(w.spawn(), 0);
  live::sleep_ms(300);                                           // let tasks settle on the scheduler
  std::map<pid_t, uint64_t> base;
  for (pid_t p : w.pids()) base[p] = live::runtime_ns(p);

  for (int i = 0; i < 30; i++) {                                 // 3 s, checked every 100 ms
    live::sleep_ms(100);
    ASSERT_TRUE(sched_->alive()) << "scheduler died under load\n" << sched_->log_tail();
    ASSERT_EQ(sched_->state(), "enabled") << "kicked out by the kernel\n" << sched_->log_tail();
  }
  // Fair share of one worker over 3 s on ncpu CPUs; require at least 5 % of it (very lenient:
  // schedulers that confine tasks to part of the machine still pass, a starved task does not).
  const uint64_t fair = 3000000000ULL * ncpu / n;
  for (pid_t p : w.pids())
    EXPECT_GE(live::runtime_ns(p) - base[p], fair / 20) << "worker " << p << " starved";
}

TEST_F(LiveScheduler, DetachesCleanlyOnSigint) {
  ASSERT_TRUE(sched_->start()) << sched_->reason();
  EXPECT_EQ(sched_->stop(), 0) << sched_->log_tail();
  EXPECT_TRUE(sched_->wait_for_state("disabled", 5)) << "state is still '" << sched_->state() << "'";
}

// ---- what experiments/slo-aware/runner/sched_load.py relies on --------------------------------------
// It starts `sudo taskset -c <monitoring cpus> build/scx_<name>` and gives the scheduler 5 s
// (50 x 0.1 s) to reach "enabled", then stops it with SIGINT.
TEST_F(LiveScheduler, AttachesWithinTheTimeTheRunnerWaits) {
  ASSERT_TRUE(sched_->start(5.0)) << sched_->reason();
}

TEST_F(LiveScheduler, StillAttachesWhenStartedUnderTaskset) {
  sched_ = std::make_unique<live::Scheduler>(bin_, std::vector<std::string>{}, "/sys/kernel/sched_ext",
                                              std::vector<std::string>{"taskset", "-c", "0"});
  ASSERT_TRUE(sched_->start(5.0)) << sched_->reason();
  EXPECT_EQ(sched_->state(), "enabled");
}

// Optional capability: loaders that advertise -n load (and verify) the BPF programs without
// attaching them. It is the cheapest kernel-side check there is and cannot take the machine over.
TEST_F(LiveScheduler, VerifyOnlyModeLoadsTheProgramsWithoutAttaching) {
  auto help = live::run_capture({bin_, "-h"}, 10);
  if (!live::help_mentions_flag(help.output, 'n')) GTEST_SKIP() << "this loader has no -n option";
  auto r = live::run_capture({bin_, "-n"}, 30);
  EXPECT_FALSE(r.timed_out);
  EXPECT_EQ(r.exit_code, 0) << r.output;
  EXPECT_NE(r.output.find("verified"), std::string::npos) << r.output;
  EXPECT_EQ(live::read_file("/sys/kernel/sched_ext/state"), "disabled") << "-n must not attach the scheduler";
}