// dyn-1 loader: start-up (floor / half / initial limit), options, the -s side-cores file, the
// one-line report, and the main loop. All of it runs the REAL scx_dyn1.c on the host.
#include "dyn1_loader_fixture.h"

// ---------------------------------------------------------------------- start-up arithmetic
struct StartCase { const char *online; int c; unsigned cap, floor, half; };
class Dyn1Startup : public Dyn1Loader, public ::testing::WithParamInterface<StartCase> {};

// README: "N starts at a quarter of the test set (-c / 4)", at least 1; "if p99 >= 50% of the SLO, at
// least half of the test set"; -c can only lower the test set, never raise it above the online CPUs.
TEST_P(Dyn1Startup, FloorIsAQuarterHalfIsHalfAndTheLimitStartsAtTheFloor) {
  const StartCase c = GetParam();
  set_online(c.online);
  std::vector<std::string> opts{"-n", "-s", side_};
  if (c.c >= 0) { opts.push_back("-c"); opts.push_back(std::to_string(c.c)); }
  ASSERT_EQ(run(opts), 0);
  auto s = state();
  EXPECT_EQ(s.cap, c.cap) << c.online << " -c " << c.c;
  EXPECT_EQ(s.floor, c.floor);
  EXPECT_EQ(s.half, c.half);
  EXPECT_EQ(s.limit, c.floor) << "starts at the floor so the side load has cores before the first p99";
  // floor is fixed in rodata before load; the limit map is written once at start
  EXPECT_EQ(seam_floor_map(), c.floor);
  EXPECT_EQ(seam_limit_map(), c.floor);
  EXPECT_EQ(seam_limit_writes(), 1u);
  // -s: cores left to the side load = cap - limit. The runner starts that many GAPBS
  // processes from experiment.config.floor (a quarter of -c when it is omitted).
  EXPECT_EQ(slurp(side_), std::to_string(c.cap - c.floor));
}
INSTANTIATE_TEST_SUITE_P(Sets, Dyn1Startup, ::testing::Values(
    StartCase{"0-15", -1, 16, 4, 8},      // no -c: every online CPU
    StartCase{"0-15", 8, 8, 2, 4},        // README example: -c 8 -> at least 2 cores for memcached
    StartCase{"0-7", 16, 8, 2, 4},        // -c above the online count is ignored
    StartCase{"0-7", 0, 8, 2, 4},         // -c 0 is ignored
    StartCase{"0-7", 4, 4, 1, 2},
    StartCase{"0-3", 3, 3, 1, 1},         // quarter would be 0: the floor is at least 1
    StartCase{"0-1", 2, 2, 1, 1},
    StartCase{"0", 1, 1, 1, 1},
    StartCase{"0-63", -1, 64, 16, 32},
    StartCase{"0-3,8-11", -1, 8, 2, 4},   // online list with a gap
    StartCase{"0,2,4,6", -1, 4, 1, 2}));  // SMT siblings offline: cores 0,2,4,6

TEST_F(Dyn1Loader, DashFSetsTheFloorAndTheLimitStartsThere) {
  set_online("0-7");
  ASSERT_EQ(run({"-n", "-c", "8", "-F", "3", "-s", side_}), 0);
  EXPECT_EQ(state().floor, 3u);
  EXPECT_EQ(state().limit, 3u);
  EXPECT_EQ(state().half, 4u);
  EXPECT_EQ(slurp(side_), "5");
  seam_reset();
  set_online("0-7");
  seam_set_online_file(online_.c_str());
  ASSERT_EQ(run({"-n", "-c", "8", "-F", "0", "-s", side_}), 0);
  EXPECT_EQ(state().floor, 1u) << "-F 0 is raised to the minimum of one core";
  EXPECT_EQ(state().limit, 1u);
  EXPECT_EQ(slurp(side_), "7");
}

TEST_F(Dyn1Loader, MinimumCoresFollowEachP99Level) {
  // A first sample has no rise, so the limit is exactly the matching line.
  struct Level { unsigned p99, want; };
  const Level levels[] = {{0, 2}, {499, 2}, {500, 4}, {699, 4}, {700, 6}};
  for (auto level : levels) {
    seam_reset();
    set_online("0-7");
    seam_set_online_file(online_.c_str());
    ASSERT_EQ(run({"-n", "-c", "8", "-M", "700:6,0:2,500:4", "-f", feedback_, "-s", side_}), 0);
    EXPECT_EQ(state().floor, 2u);
    EXPECT_EQ(state().limit, 2u);
    feed(1, level.p99);
    tick();
    EXPECT_EQ(limit(), level.want) << "p99 " << level.p99;
  }
}

TEST_F(Dyn1Loader, OneFloorLevelDoesNotJumpToHalfTheTestSet) {
  set_online("0-7");
  ASSERT_EQ(run({"-n", "-c", "8", "-M", "0:1", "-f", feedback_, "-s", side_}), 0);
  EXPECT_EQ(state().floor, 1u);
  EXPECT_EQ(state().limit, 1u);
  feed(1, 500);
  tick();
  EXPECT_EQ(limit(), 1u) << "a list with no half line does not apply the half-SLO step";
}

TEST_F(Dyn1Loader, OnlineCountFallsBackWhenTheSysfsFileIsMissingOrEmpty) {
  seam_set_online_file("/nonexistent/online");
  ASSERT_EQ(run({"-n"}), 0);
  EXPECT_EQ(state().cap, 64u) << "unreadable: assume MAX_CPUS";
  seam_reset();
  set_online("");
  seam_set_online_file(online_.c_str());
  ASSERT_EQ(run({"-n"}), 0);
  EXPECT_EQ(state().cap, 1u) << "empty file: at least one CPU";
}

TEST_F(Dyn1Loader, NoSideFileWithoutDashS) {
  set_online("0-7");
  ASSERT_EQ(run({"-n", "-c", "8"}), 0);
  EXPECT_FALSE(exists(side_));
  EXPECT_FALSE(exists(side_ + ".tmp"));
}

// ---------------------------------------------------------------------- the -s side-cores file
TEST_F(Dyn1Loader, SideFileIsRewrittenOnlyWhenTheLimitChanges) {
  start(8);                                   // limit 2 -> 6 cores for the side load
  EXPECT_EQ(slurp(side_), "6");
  ::unlink(side_.c_str());
  feed(1, 100);                               // slack at the floor: nothing changes
  tick(3);
  EXPECT_FALSE(exists(side_)) << "the file must not be touched while the limit is unchanged";
  feed(2, 400);                               // +300 us since last second: +3 cores -> 5
  tick();
  EXPECT_EQ(limit(), 5u);
  EXPECT_EQ(slurp(side_), "3");
  feed(3, 900);                               // +500 us: the rest of the test set
  tick();
  EXPECT_EQ(limit(), 8u);
  EXPECT_EQ(slurp(side_), "0");
}

TEST_F(Dyn1Loader, SideFileIsPublishedAtomically) {
  start(8);
  feed(1, 900);
  tick(4);
  EXPECT_FALSE(exists(side_ + ".tmp")) << "written to .tmp then renamed: no temporary file may remain";
  EXPECT_TRUE(exists(side_));
}

// ---------------------------------------------------------------------- options
TEST_F(Dyn1Loader, VerifyOnlyLoadsButNeverAttachesNorLoops) {
  set_online("0-7");
  testing::internal::CaptureStdout();
  EXPECT_EQ(run({"-n"}), 0);
  std::string out = testing::internal::GetCapturedStdout();
  EXPECT_NE(out.find("BPF scheduler programs verified without attachment"), std::string::npos) << out;
  EXPECT_EQ(seam_loads(), 1u);
  EXPECT_EQ(seam_attaches(), 0u);
  EXPECT_EQ(seam_sleeps(), 0u);
}

TEST_F(Dyn1Loader, HelpListsEveryOptionAndExitsSuccessfully) {
  testing::internal::CaptureStderr();
  EXPECT_EQ(run({"-h"}), 0);
  std::string help = testing::internal::GetCapturedStderr();
  for (char f : {'n', 'v', 'c', 'F', 'M', 'C', 'S', 'R', 'b', 'B', 'f', 's', 'h'})
    EXPECT_TRUE(live::help_mentions_flag(help, f)) << "-" << f << " is not documented in:\n" << help;
  EXPECT_EQ(seam_loads(), 0u) << "-h must not load anything";
}

TEST_F(Dyn1Loader, UnknownOptionFailsWithTheUsage) {
  testing::internal::CaptureStderr();
  EXPECT_EQ(run({"-x"}), 1);
  std::string err = testing::internal::GetCapturedStderr();
  EXPECT_NE(err.find("Usage:"), std::string::npos) << err;
  EXPECT_EQ(seam_attaches(), 0u);
}

// ---------------------------------------------------------------------- the main loop
TEST_F(Dyn1Loader, LoopReadsFeedbackAndReportsEveryHundredMilliseconds) {
  set_online("0-7");
  feed(1, 900);                               // sustained violation from the very first tick
  seam_set_loop_iterations(3);
  testing::internal::CaptureStdout();
  ASSERT_EQ(run({"-c", "8", "-f", feedback_, "-s", side_}), 0);
  std::string out = testing::internal::GetCapturedStdout();
  EXPECT_EQ(seam_attaches(), 1u);
  EXPECT_EQ(seam_link_destroys(), 1u) << "detached once the loop ends";
  EXPECT_EQ(seam_sleeps(), 3u) << "one 10 ms sleep per iteration";
  size_t reports = 0;
  for (size_t p = out.find("slo_limit="); p != std::string::npos; p = out.find("slo_limit=", p + 1)) reports++;
  EXPECT_EQ(reports, 4u) << "3 iterations + the final report after detaching\n" << out;
  EXPECT_EQ(limit(), 7u) << "2 -> half (4) + 1 = 5, then +1 per tick: 6, 7";
  EXPECT_NE(out.find("slo_limit=7 p99_us=900 slo_us=1000"), std::string::npos) << out;
}

// ---------------------------------------------------------------------- the report line
namespace {
std::string capture_report() {
  testing::internal::CaptureStdout();
  seam_report();
  return testing::internal::GetCapturedStdout();
}
}  // namespace

TEST_F(Dyn1Loader, ReportIsOneLineWithTheDocumentedKeysInOrder) {
  start(8);
  std::string line = capture_report();
  std::regex format("^slo_runnable=\\d+ side_runnable=\\d+ other_runnable=\\d+ slo_cpus=\\S+ slo_limit=\\d+ "
                    "p99_us=\\d+ slo_us=\\d+ enq_slo=\\d+ enq_side=\\d+ enq_other=\\d+ local=\\d+ "
                    "batch_switches=\\d+ batch_jobs=\\d+ dt_ms=10 idle_pct=\\d+\\n$");
  EXPECT_TRUE(std::regex_match(line, format)) << line;
}

TEST_F(Dyn1Loader, ReportValuesComeFromTheMapsAndTheFeedback) {
  start(8);
  seam_set_runnable(1, 3);                    // runnable[CLASS_SLO]
  seam_set_runnable(2, 5);                    // runnable[CLASS_SIDE]
  seam_set_runnable(0, 7);                    // runnable[CLASS_OTHER]
  seam_set_stat(1, 0, 10); seam_set_stat(1, 3, 5);      // per-CPU counters are summed
  seam_set_stat(2, 1, 20);
  seam_set_stat(0, 2, 30);
  seam_set_stat(3, 0, 40);
  feed(1, 450, 900);
  tick();
  auto kv = live::parse_report(capture_report());
  EXPECT_EQ(kv["slo_runnable"], "3");
  EXPECT_EQ(kv["side_runnable"], "5");
  EXPECT_EQ(kv["other_runnable"], "7");
  EXPECT_EQ(kv["enq_slo"], "15");
  EXPECT_EQ(kv["enq_side"], "20");
  EXPECT_EQ(kv["enq_other"], "30");
  EXPECT_EQ(kv["local"], "40");
  EXPECT_EQ(kv["slo_limit"], std::to_string(limit()));
  EXPECT_EQ(kv["p99_us"], "450");
  EXPECT_EQ(kv["slo_us"], "900");
}

TEST_F(Dyn1Loader, SloCpusListsTheMemcachedCoresAscendingAndDashWhenNone) {
  start(8);
  EXPECT_EQ(live::parse_report(capture_report())["slo_cpus"], "-");
  for (unsigned cpu : {5u, 1u, 0u}) seam_set_cpu_class(cpu, 1);   // CLASS_SLO
  seam_set_cpu_class(2, 2);                                       // CLASS_SIDE: not listed
  EXPECT_EQ(live::parse_report(capture_report())["slo_cpus"], "0,1,5");
}

// The plot script parses this line with two regexes. If either side drifts, plots silently break.
TEST_F(Dyn1Loader, ReportMatchesWhatPlotCpusPyParses) {
  start(8);
  for (unsigned cpu : {0u, 2u, 4u}) seam_set_cpu_class(cpu, 1);
  std::string line = capture_report();
  std::smatch m;
  ASSERT_TRUE(std::regex_search(line, m, std::regex("slo_cpus=(\\S+)"))) << line;
  EXPECT_EQ(m[1].str(), "0,2,4");
  ASSERT_TRUE(std::regex_search(line, m, std::regex("dt_ms=(\\d+)"))) << line;
  EXPECT_EQ(m[1].str(), "10");

  std::string py = live::read_file(std::string(SCHEDULER_DIR) + "/../../experiments/slo-aware/data/plot_cpus.py");
  if (py.empty()) GTEST_SKIP() << "plot_cpus.py not found next to the scheduler";
  EXPECT_NE(py.find("slo_cpus=(\\S+)"), std::string::npos) << "plot_cpus.py no longer parses slo_cpus=";
  EXPECT_NE(py.find("dt_ms=(\\d+)"), std::string::npos) << "plot_cpus.py no longer parses dt_ms=";
}

TEST_F(Dyn1Loader, P99SamplingDisabledUsesUtilForMinimumAndShedding) {
  set_online("0-3");
  ASSERT_EQ(run({"-n", "-c", "4", "-P", "0", "-M", "0:1,30:2,50:4",
                 "-C", "0", "-A", "70", "-D", "50", "-f", feedback_, "-s", side_}), 0);
  EXPECT_EQ(state().floor, 1u);
  EXPECT_EQ(limit(), 1u);

  // High p99 and large p99 rise are ignored when -P 0; 10% util stays at floor 1.
  use_idle(90);
  feed(1, 500);
  tick(2);
  feed(2, 950);
  tick(2);
  EXPECT_EQ(limit(), 1u);
  EXPECT_EQ(state().feedback_p99_us, 0u);

  // 35% util (>= 30) raises minimum-cores to 2.
  use_idle(65);
  tick(2);
  EXPECT_EQ(limit(), 2u);
  EXPECT_EQ(slurp(side_), "2");

  // 55% util (>= 50) raises minimum-cores to 4.
  use_idle(45);
  tick(2);
  EXPECT_EQ(limit(), 4u);
  EXPECT_EQ(slurp(side_), "0");

  // 40% util (< 50 remove-core-if-below, >= 30 util-over) sheds down to 2, not below.
  use_idle(60);
  tick(10);
  EXPECT_EQ(limit(), 2u);
  EXPECT_EQ(slurp(side_), "2");

  // 0% util (< 50 remove-core-if-below) sheds down to floor 1.
  use_idle(100);
  tick(10);
  EXPECT_EQ(limit(), 1u);
  EXPECT_EQ(slurp(side_), "3");
}

TEST_F(Dyn1Loader, P99SamplingDisabledGrowsAndShedsOnUtilizationWithoutM) {
  set_online("0-3");
  ASSERT_EQ(run({"-n", "-c", "4", "-P", "0", "-F", "1", "-A", "70", "-D", "50", "-C", "0"}), 0);
  EXPECT_EQ(limit(), 1u);

  // 80% util (> 70 add-core-if-over) adds a core, without jumping to half.
  use_idle(20);
  tick(2);
  EXPECT_EQ(limit(), 2u);

  // 100% idle (0% util < 50 remove-core-if-below) sheds back to floor 1.
  use_idle(100);
  tick(10);
  EXPECT_EQ(limit(), 1u);
}