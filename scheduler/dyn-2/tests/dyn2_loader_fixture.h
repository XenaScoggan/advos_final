// Shared fixture for the tests that drive the REAL scx_dyn2.c loader (see seam/loader_seam.h).
#ifndef DYN2_LOADER_FIXTURE_H
#define DYN2_LOADER_FIXTURE_H
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cstdlib>
#include <regex>
#include <string>
#include <vector>
#include "live_harness.h"
extern "C" {
#include "loader_seam.h"
}

class Dyn2Loader : public ::testing::Test {
 protected:
  static constexpr unsigned kSlo = 1000;   // SLO used by the tests (us)

  void SetUp() override {
    seam_reset();
    char tmpl[] = "/tmp/dyn2-loader-XXXXXX";
    dir_ = mkdtemp(tmpl);
    online_ = dir_ + "/online";
    feedback_ = dir_ + "/slo-feedback";
    side_ = dir_ + "/side-cores";
    seam_set_online_file(online_.c_str());
  }
  void TearDown() override {
    for (auto f : {online_, feedback_, side_, side_ + ".tmp", feedback_ + ".tmp"}) ::unlink(f.c_str());
    ::rmdir(dir_.c_str());
  }
  void set_online(const std::string &list) { live::write_file(online_, list + "\n"); }

  // Runs the loader's real main(). The loader keeps pointers into argv (-f / -s paths), as in a real
  // process where argv lives until exit, so the arguments are kept alive in the fixture.
  int run(const std::vector<std::string> &options) {
    args_.assign(1, "scx_dyn-2");
    args_.insert(args_.end(), options.begin(), options.end());
    argv_.clear();
    for (auto &a : args_) argv_.push_back(const_cast<char *>(a.c_str()));
    argv_.push_back(nullptr);
    return seam_main(static_cast<int>(args_.size()), argv_.data());
  }
  // A loader started the way the runner does it: -c <cores> -f <feedback> -s <side>, but verify-only so
  // that it returns right after its initial setup and the tests then drive read_feedback() by hand.
  void start(unsigned cores) {
    set_online("0-" + std::to_string(cores - 1));
    ASSERT_EQ(run({"-n", "-c", std::to_string(cores), "-f", feedback_, "-s", side_}), 0);
    ASSERT_EQ(state().cap, cores);
    baseline_limit_writes_ = seam_limit_writes();
  }
  void feed(unsigned seq, unsigned p99_us, unsigned slo_us = kSlo) {
    ASSERT_TRUE(live::write_feedback(feedback_, seq, p99_us, slo_us));
  }
  void tick(int n = 1) { for (int i = 0; i < n; i++) seam_read_feedback(); }
  unsigned limit() const { return state().limit; }
  seam_loader_state state() const { seam_loader_state s; seam_state_get(&s); return s; }
  // limit after each of n ticks of the current feedback
  std::vector<unsigned> ticks(int n) {
    std::vector<unsigned> v;
    for (int i = 0; i < n; i++) { tick(); v.push_back(limit()); }
    return v;
  }
  // Drive the limit up to the cap with sustained violation.
  void fill_to_cap() { feed(1000, 3 * kSlo); tick(20); ASSERT_EQ(limit(), state().cap); }
  std::string slurp(const std::string &p) const { return live::read_file(p); }
  bool exists(const std::string &p) const { struct stat sb; return stat(p.c_str(), &sb) == 0; }

  std::vector<std::string> args_;
  std::vector<char *> argv_;
  std::string dir_, online_, feedback_, side_;
  unsigned baseline_limit_writes_ = 0;
};
#endif