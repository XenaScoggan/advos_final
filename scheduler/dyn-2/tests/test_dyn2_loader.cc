// dyn-2's userspace loader (scx_dyn2.c). It decides nothing: options go to rodata before load, the memtier
// sample goes to the kernel's safety net, the kernel's core count comes back out as the side-cores file and
// the report line.
#include "dyn2_loader_fixture.h"

namespace {
std::string capture_report() {
  testing::internal::CaptureStdout();
  seam_report();
  return testing::internal::GetCapturedStdout();
}
constexpr unsigned long long kUs = 1000ULL, kMs = 1000000ULL;
}  // namespace

// ---------------------------------------------------------------------- options -> rodata
TEST_F(Dyn2Loader, DefaultsAreTheDocumentedOnes) {
  set_online("0-7");
  ASSERT_EQ(run({"-n"}), 0);
  auto r = rodata();
  EXPECT_EQ(r.slo_cap, 8u) << "every online CPU";
  EXPECT_EQ(r.slo_floor, 1u);
  EXPECT_EQ(r.borrow_on, 1u);
  EXPECT_EQ(r.borrow_slice_ns, 200 * kUs);
  EXPECT_EQ(r.batch_on, 1u);
  EXPECT_EQ(r.batch_ns, 200 * kMs);
  EXPECT_EQ(r.period_ns, 1 * kMs);
  EXPECT_EQ(r.delay_hi_ns, 50 * kUs);
  EXPECT_EQ(r.delay_lo_ns, 10 * kUs);
  EXPECT_EQ(r.util_hi, 80u);
  EXPECT_EQ(r.util_lo, 40u);
  EXPECT_EQ(r.calm_periods, 50u) << "50 ms of 1 ms periods";
}

TEST_F(Dyn2Loader, EveryOptionReachesTheKernel) {
  set_online("0-7");
  ASSERT_EQ(run({"-n", "-c", "4", "-F", "2", "-w", "0", "-W", "300", "-b", "0", "-B", "500", "-P", "500",
                 "-D", "80", "-d", "20", "-U", "70", "-u", "30", "-K", "100"}),
            0);
  auto r = rodata();
  EXPECT_EQ(r.slo_cap, 4u);
  EXPECT_EQ(r.slo_floor, 2u);
  EXPECT_EQ(r.borrow_on, 0u);
  EXPECT_EQ(r.borrow_slice_ns, 300 * kUs);
  EXPECT_EQ(r.batch_on, 0u);
  EXPECT_EQ(r.batch_ns, 500 * kMs);
  EXPECT_EQ(r.period_ns, 500 * kUs);
  EXPECT_EQ(r.delay_hi_ns, 80 * kUs);
  EXPECT_EQ(r.delay_lo_ns, 20 * kUs);
  EXPECT_EQ(r.util_hi, 70u);
  EXPECT_EQ(r.util_lo, 30u);
  EXPECT_EQ(r.calm_periods, 200u) << "100 ms of 500 us periods";
}

TEST_F(Dyn2Loader, ATestSetLargerThanTheMachineIsTheMachine) {
  set_online("0-3");
  ASSERT_EQ(run({"-n", "-c", "16"}), 0);
  EXPECT_EQ(rodata().slo_cap, 4u);
}

TEST_F(Dyn2Loader, TheFloorIsBetweenOneAndTheTestSet) {
  set_online("0-7");
  ASSERT_EQ(run({"-n", "-c", "4", "-F", "0"}), 0);
  EXPECT_EQ(rodata().slo_floor, 1u);
  seam_reset(); seam_set_online_file(online_.c_str());
  ASSERT_EQ(run({"-n", "-c", "4", "-F", "9"}), 0);
  EXPECT_EQ(rodata().slo_floor, 4u);
}

TEST_F(Dyn2Loader, TooShortPeriodsAndSlicesAreRaised) {
  set_online("0-7");
  ASSERT_EQ(run({"-n", "-P", "1", "-W", "1"}), 0);
  EXPECT_EQ(rodata().period_ns, 100 * kUs);
  EXPECT_EQ(rodata().borrow_slice_ns, 10 * kUs);
}

TEST_F(Dyn2Loader, ACalmTimeShorterThanOnePeriodIsOnePeriod) {
  set_online("0-7");
  ASSERT_EQ(run({"-n", "-P", "2000", "-K", "1"}), 0);
  EXPECT_EQ(rodata().calm_periods, 1u);
}

TEST_F(Dyn2Loader, OnlineCountFallsBackWhenTheSysfsFileIsMissingOrEmpty) {
  seam_set_online_file("/nonexistent/online");
  ASSERT_EQ(run({"-n"}), 0);
  EXPECT_EQ(state().cap, 64u) << "unreadable: assume MAX_CPUS";
  seam_reset();
  set_online("");
  seam_set_online_file(online_.c_str());
  ASSERT_EQ(run({"-n"}), 0);
  EXPECT_EQ(state().cap, 1u) << "empty file: at least one CPU";
}

// ---------------------------------------------------------------------- -f: the safety net
TEST_F(Dyn2Loader, ANewMemtierSampleIsForwardedToTheKernel) {
  start(8);
  feed(1, 850, 1000);
  poll();
  EXPECT_EQ(seam_guard_p99(), 850u);
  EXPECT_EQ(seam_guard_slo(), 1000u);
  EXPECT_EQ(seam_guard_writes(), 1u);
}

TEST_F(Dyn2Loader, TheSameSampleIsForwardedOnce) {
  start(8);
  feed(1, 850);
  poll(5);
  EXPECT_EQ(seam_guard_writes(), 1u);
  feed(2, 300);
  poll();
  EXPECT_EQ(seam_guard_writes(), 2u);
  EXPECT_EQ(seam_guard_p99(), 300u);
}

TEST_F(Dyn2Loader, UnusableLinesAreIgnored) {
  start(8);
  for (std::string bad : {"", "garbage\n", "1 2\n", "0 500 1000\n", "3 500 0\n"}) {
    live::write_file(feedback_, bad);
    poll();
  }
  EXPECT_EQ(seam_guard_writes(), 0u);
  EXPECT_EQ(state().feedback_seq, 0u);
}

TEST_F(Dyn2Loader, WithoutAFeedbackFileTheKernelGetsNoSample) {
  set_online("0-7");
  ASSERT_EQ(run({"-n", "-c", "8"}), 0);
  feed(1, 900);
  poll(3);
  EXPECT_EQ(seam_guard_writes(), 0u);
}

// ---------------------------------------------------------------------- -s: the side-cores file
TEST_F(Dyn2Loader, TheSideFileStartsAtTheFloor) {
  start(8, 2);
  EXPECT_EQ(slurp(side_), "6");
}

TEST_F(Dyn2Loader, TheSideFileFollowsTheKernelsDecision) {
  start(8, 2);
  seam_set_kernel_limit(2);
  poll();
  seam_set_kernel_limit(5);
  poll();
  EXPECT_EQ(state().limit, 5u);
  EXPECT_EQ(slurp(side_), "3");
  seam_set_kernel_limit(8);
  poll();
  EXPECT_EQ(slurp(side_), "0");
}

TEST_F(Dyn2Loader, TheSideFileIsRewrittenOnlyWhenTheCountChanges) {
  start(8, 2);
  seam_set_kernel_limit(2);
  poll();
  ::unlink(side_.c_str());
  poll(5);
  EXPECT_FALSE(exists(side_)) << "the file must not be touched while the count is unchanged";
  seam_set_kernel_limit(3);
  poll();
  EXPECT_EQ(slurp(side_), "5");
}

TEST_F(Dyn2Loader, TheSideFileIsPublishedAtomically) {
  start(8);
  for (unsigned n = 2; n <= 8; n++) { seam_set_kernel_limit(n); poll(); }
  EXPECT_FALSE(exists(side_ + ".tmp")) << "written to .tmp then renamed: no temporary file may remain";
  EXPECT_TRUE(exists(side_));
}

TEST_F(Dyn2Loader, NoSideFileWithoutDashS) {
  set_online("0-7");
  ASSERT_EQ(run({"-n", "-c", "8"}), 0);
  seam_set_kernel_limit(5);
  poll();
  EXPECT_FALSE(exists(side_));
  EXPECT_FALSE(exists(side_ + ".tmp"));
}

// ---------------------------------------------------------------------- lifecycle
TEST_F(Dyn2Loader, VerifyOnlyLoadsButNeverAttachesNorLoops) {
  set_online("0-7");
  testing::internal::CaptureStdout();
  EXPECT_EQ(run({"-n"}), 0);
  std::string out = testing::internal::GetCapturedStdout();
  EXPECT_NE(out.find("BPF scheduler programs verified without attachment"), std::string::npos) << out;
  EXPECT_EQ(seam_loads(), 1u);
  EXPECT_EQ(seam_attaches(), 0u);
  EXPECT_EQ(seam_sleeps(), 0u);
}

TEST_F(Dyn2Loader, HelpListsEveryOptionAndExitsSuccessfully) {
  testing::internal::CaptureStderr();
  EXPECT_EQ(run({"-h"}), 0);
  std::string help = testing::internal::GetCapturedStderr();
  for (char f : {'n', 'v', 'c', 'F', 'f', 's', 'w', 'W', 'b', 'B', 'P', 'D', 'd', 'U', 'u', 'K', 'h'})
    EXPECT_TRUE(live::help_mentions_flag(help, f)) << "-" << f << " is not documented in:\n" << help;
  EXPECT_EQ(seam_loads(), 0u) << "-h must not load anything";
}

TEST_F(Dyn2Loader, UnknownOptionFailsWithTheUsage) {
  testing::internal::CaptureStderr();
  EXPECT_EQ(run({"-x"}), 1);
  std::string err = testing::internal::GetCapturedStderr();
  EXPECT_NE(err.find("Usage:"), std::string::npos) << err;
  EXPECT_EQ(seam_attaches(), 0u);
}

TEST_F(Dyn2Loader, TheLoopPollsAndReportsEveryHundredMilliseconds) {
  set_online("0-7");
  feed(1, 900);
  seam_set_kernel_limit(6);
  seam_set_loop_iterations(3);
  testing::internal::CaptureStdout();
  ASSERT_EQ(run({"-c", "8", "-f", feedback_, "-s", side_}), 0);
  std::string out = testing::internal::GetCapturedStdout();
  EXPECT_EQ(seam_attaches(), 1u);
  EXPECT_EQ(seam_link_destroys(), 1u) << "detached once the loop ends";
  EXPECT_EQ(seam_sleeps(), 3u) << "one 100 ms sleep per iteration";
  size_t reports = 0;
  for (size_t p = out.find("slo_limit="); p != std::string::npos; p = out.find("slo_limit=", p + 1)) reports++;
  EXPECT_EQ(reports, 4u) << "3 iterations + the final report after detaching\n" << out;
  EXPECT_EQ(seam_guard_p99(), 900u);
  EXPECT_EQ(slurp(side_), "2");
  EXPECT_NE(out.find("slo_limit=6 p99_us=900 slo_us=1000"), std::string::npos) << out;
}

// ---------------------------------------------------------------------- the report line
TEST_F(Dyn2Loader, ReportIsOneLineWithTheDocumentedKeysInOrder) {
  start(8);
  std::string line = capture_report();
  std::regex format("^slo_runnable=\\d+ side_runnable=\\d+ other_runnable=\\d+ slo_cpus=\\S+ slo_limit=\\d+ "
                    "p99_us=\\d+ slo_us=\\d+ delay_us=\\d+ util_pct=\\d+ lend=\\d+ periods=\\d+ "
                    "enq_slo=\\d+ enq_side=\\d+ enq_other=\\d+ local=\\d+ "
                    "batch_switches=\\d+ batch_jobs=\\d+ borrows=\\d+ preempts=\\d+ dt_ms=100\\n$");
  EXPECT_TRUE(std::regex_match(line, format)) << line;
}

TEST_F(Dyn2Loader, ReportValuesComeFromTheMapsAndTheFeedback) {
  start(8);
  seam_set_runnable(1, 3);
  seam_set_runnable(2, 5);
  seam_set_runnable(0, 7);
  seam_set_stat(1, 0, 10); seam_set_stat(1, 3, 5);      // per-CPU counters are summed
  seam_set_stat(2, 1, 20);
  seam_set_stat(0, 2, 30);
  seam_set_stat(3, 0, 40);
  seam_set_stat(6, 0, 11); seam_set_stat(6, 1, 1);      // borrows
  seam_set_stat(7, 2, 4);                               // preempts
  seam_set_kernel_limit(4);
  seam_set_ctrl_report(37500, 64, 1, 1234);
  feed(1, 450, 900);
  poll();
  auto kv = live::parse_report(capture_report());
  EXPECT_EQ(kv["slo_runnable"], "3");
  EXPECT_EQ(kv["side_runnable"], "5");
  EXPECT_EQ(kv["other_runnable"], "7");
  EXPECT_EQ(kv["enq_slo"], "15");
  EXPECT_EQ(kv["enq_side"], "20");
  EXPECT_EQ(kv["enq_other"], "30");
  EXPECT_EQ(kv["local"], "40");
  EXPECT_EQ(kv["borrows"], "12");
  EXPECT_EQ(kv["preempts"], "4");
  EXPECT_EQ(kv["slo_limit"], "4") << "the kernel's count, not the loader's";
  EXPECT_EQ(kv["p99_us"], "450");
  EXPECT_EQ(kv["slo_us"], "900");
  EXPECT_EQ(kv["delay_us"], "37") << "ns -> us, truncated";
  EXPECT_EQ(kv["util_pct"], "64");
  EXPECT_EQ(kv["lend"], "1");
  EXPECT_EQ(kv["periods"], "1234");
}

TEST_F(Dyn2Loader, SloCpusListsTheMemcachedCoresAscendingAndDashWhenNone) {
  start(8);
  EXPECT_EQ(live::parse_report(capture_report())["slo_cpus"], "-");
  for (unsigned cpu : {5u, 1u, 0u}) seam_set_cpu_class(cpu, 1);   // CLASS_SLO
  seam_set_cpu_class(2, 2);                                       // CLASS_SIDE: not listed
  EXPECT_EQ(live::parse_report(capture_report())["slo_cpus"], "0,1,5");
}

// The plot script parses this line with regexes. If either side drifts, plots silently break.
TEST_F(Dyn2Loader, ReportMatchesWhatPlotCpusPyParses) {
  start(8);
  for (unsigned cpu : {0u, 2u, 4u}) seam_set_cpu_class(cpu, 1);
  std::string line = capture_report();
  std::smatch m;
  ASSERT_TRUE(std::regex_search(line, m, std::regex("slo_cpus=(\\S+)"))) << line;
  EXPECT_EQ(m[1].str(), "0,2,4");
  ASSERT_TRUE(std::regex_search(line, m, std::regex("dt_ms=(\\d+)"))) << line;
  EXPECT_EQ(m[1].str(), "100");

  std::string py = live::read_file(std::string(SCHEDULER_DIR) + "/../../experiments/slo-aware/data/plot_cpus.py");
  if (py.empty()) GTEST_SKIP() << "plot_cpus.py not found next to the scheduler";
  EXPECT_NE(py.find("slo_cpus=(\\S+)"), std::string::npos) << "plot_cpus.py no longer parses slo_cpus=";
  EXPECT_NE(py.find("dt_ms=(\\d+)"), std::string::npos) << "plot_cpus.py no longer parses dt_ms=";
}