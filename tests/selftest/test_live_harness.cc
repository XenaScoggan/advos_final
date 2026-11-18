// Self-test of the live harness itself. Runs anywhere (no root, no sched_ext): the "scheduler" is a
// shell script and "sysfs" a temporary directory. If these pass, a live-test failure on the VM is
// about the scheduler, not about the harness.
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <cstdlib>
#include "live_harness.h"

namespace {
    struct Fake {
      std::string dir;
      Fake() {
        char tmpl[] = "/tmp/live-selftest-XXXXXX";
        dir = mkdtemp(tmpl);
        live::write_file(dir + "/state", "disabled\n");
        setenv("FAKE_SYSFS", dir.c_str(), 1);
      }
      std::string script(const std::string &name, const std::string &body) {
        std::string p = dir + "/" + name;
        live::write_file(p, "#!/bin/sh\n" + body);
        chmod(p.c_str(), 0755);
        return p;
      }
    };
    
    // attaches after 0.2 s, detaches on SIGINT
    const char *kWellBehaved =
        "trap 'echo disabled > \"$FAKE_SYSFS/state\"; exit 0' INT TERM\n"
        "sleep 0.2; echo enabled > \"$FAKE_SYSFS/state\"\n"
        "while true; do sleep 0.05; done\n";
    }  // namespace
    
    TEST(Harness, ParsesCpuLists) {
      EXPECT_EQ(live::parse_cpu_list("0-3,8-9"), (std::vector<int>{0, 1, 2, 3, 8, 9}));
      EXPECT_EQ(live::parse_cpu_list("0"), (std::vector<int>{0}));
      EXPECT_TRUE(live::parse_cpu_list("").empty());
    }
    
    TEST(Harness, CountsPossibleCpusFromAFile) {
      Fake f;
      live::write_file(f.dir + "/possible", "0-7\n");
      EXPECT_EQ(live::nr_possible_cpus(f.dir + "/possible"), 8u);
      EXPECT_GE(live::nr_possible_cpus(), 1u);
    }
    
    TEST(Harness, StartsWaitsForEnabledAndStopsCleanly) {
      Fake f;
      live::Scheduler s(f.script("good.sh", kWellBehaved), {}, f.dir);
      ASSERT_TRUE(s.start(5)) << s.reason();
      EXPECT_EQ(s.state(), "enabled");
      EXPECT_TRUE(s.alive());
      EXPECT_EQ(s.stop(5), 0);
      EXPECT_TRUE(s.wait_for_state("disabled", 2));
      EXPECT_FALSE(s.alive());
    }
    
    TEST(Harness, ReportsASchedulerThatExitsBeforeAttaching) {
      Fake f;
      live::Scheduler s(f.script("bad.sh", "echo 'libbpf: failed to load' >&2\nexit 3\n"), {}, f.dir);
      EXPECT_FALSE(s.start(5));
      EXPECT_NE(s.reason().find("exit status 3"), std::string::npos) << s.reason();
      EXPECT_NE(s.reason().find("failed to load"), std::string::npos) << "log tail must be shown";
    }
    
    TEST(Harness, TimesOutWhenTheKernelNeverReportsEnabled) {
      Fake f;
      live::Scheduler s(f.script("hang.sh",
          "trap 'exit 0' INT TERM\nwhile true; do sleep 0.05; done\n"), {}, f.dir);
      EXPECT_FALSE(s.start(0.5));
      EXPECT_NE(s.reason().find("never became 'enabled'"), std::string::npos) << s.reason();
      EXPECT_FALSE(s.alive()) << "the hung loader must have been stopped";
    }
    
    TEST(Harness, RejectsAMissingBinary) {
      Fake f;
      live::Scheduler s(f.dir + "/does-not-exist", {}, f.dir);
      EXPECT_FALSE(s.start(1));
      EXPECT_NE(s.reason().find("not an executable"), std::string::npos);
    }
    
    TEST(Harness, FindsTheSchedulerBinaryInBuild) {
      Fake f;
      mkdir((f.dir + "/build").c_str(), 0755);
      f.script("build/scx_thing", "exit 0\n");
      f.script("build/scx_thing.bpf.o", "exit 0\n");   // must be ignored (has an extension)
      unsetenv("SCHEDULER_BIN");
      EXPECT_EQ(live::find_scheduler_binary(f.dir), f.dir + "/build/scx_thing");
      EXPECT_EQ(live::find_scheduler_binary(f.dir + "/nowhere"), "");
      setenv("SCHEDULER_BIN", "/x/y", 1);
      EXPECT_EQ(live::find_scheduler_binary(f.dir), "/x/y");
      unsetenv("SCHEDULER_BIN");
    }
    
    TEST(Harness, WorkersConsumeCpuAndAreObservable) {
      live::Workers w;
      pid_t p = w.spawn();
      ASSERT_GT(p, 0);
      live::sleep_ms(400);
      EXPECT_GT(live::runtime_ns(p), 50u * 1000 * 1000) << "a busy worker must accumulate CPU time";
      auto seen = live::sample_cpus(w.pids(), 100);
      ASSERT_FALSE(seen[p].empty());
      for (int c : seen[p]) { EXPECT_GE(c, 0); EXPECT_LT(static_cast<unsigned>(c), live::nr_possible_cpus()); }
      w.kill_all();
      EXPECT_TRUE(w.pids().empty());
    }
    
    TEST(Harness, CgroupCreateIsIdempotentAndCleansUpOnlyWhatItCreated) {
      Fake f;
      std::string path = f.dir + "/cg";
      {
        live::Cgroup cg(path);
        ASSERT_TRUE(cg.create());
        struct stat sb;
        EXPECT_EQ(stat(path.c_str(), &sb), 0);
      }
      struct stat sb;
      EXPECT_NE(stat(path.c_str(), &sb), 0) << "created by the object: removed on destruction";
      mkdir(path.c_str(), 0755);                       // pre-existing directory
      { live::Cgroup cg(path); EXPECT_TRUE(cg.create()); }
      EXPECT_EQ(stat(path.c_str(), &sb), 0) << "pre-existing: must be left alone";
}