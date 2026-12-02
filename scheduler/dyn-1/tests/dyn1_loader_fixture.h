// Shared fixture for the tests that drive the REAL scx_dyn1.c loader (see seam/loader_seam.h).
#ifndef DYN1_LOADER_FIXTURE_H
#define DYN1_LOADER_FIXTURE_H
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cstdlib>
#include <functional>
#include <regex>
#include <string>
#include <vector>
#include "live_harness.h"
extern "C" {
#include "loader_seam.h"
}

class Dyn1Loader : public ::testing::Test {
 protected:
  static constexpr unsigned kSlo = 1000;   // SLO used by the tests (us)

  void SetUp() override {
    seam_reset();
    char tmpl[] = "/tmp/dyn1-loader-XXXXXX";
    dir_ = mkdtemp(tmpl);
    online_ = dir_ + "/online";
    feedback_ = dir_ + "/slo-feedback";
    side_ = dir_ + "/side-cores";
    stat_ = dir_ + "/stat";
    seam_set_online_file(online_.c_str());
  }
  void TearDown() override {
    for (auto f : {online_, feedback_, side_, side_ + ".tmp", feedback_ + ".tmp", stat_}) ::unlink(f.c_str());
    ::rmdir(dir_.c_str());
  }
  void set_online(const std::string &list) { live::write_file(online_, list + "\n"); }

  // Runs the loader's real main(). The loader keeps pointers into argv (-f / -s paths), as in a real
  // process where argv lives until exit, so the arguments are kept alive in the fixture.
  int run(const std::vector<std::string> &options) {
    args_.assign(1, "scx_dyn-1");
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
  // Percent idle of the cores memcached holds. Side cores in the fake /proc/stat stay busy.
  void use_idle(int pct) {
    idle_for_ = [pct](unsigned) { return pct; };
    seam_set_stat_file(stat_.c_str());
  }
  void use_idle_for(std::function<int(unsigned)> fn) {
    idle_for_ = std::move(fn);
    seam_set_stat_file(stat_.c_str());
  }
  // Limits each time the core count changes, then `hold` ticks with no change.
  std::vector<unsigned> watch_sheds(int hold = 700) {
    std::vector<unsigned> changed;
    unsigned prev = limit();
    int steady = 0;
    for (int i = 0; i < 6000 && steady < hold; i++) {
      tick();
      if (limit() != prev) {
        changed.push_back(limit());
        prev = limit();
        steady = 0;
      } else {
        steady++;
      }
    }
    return changed;
  }
  void tick(int n = 1) {
    for (int i = 0; i < n; i++) {
      publish_idle();
      seam_read_feedback();
    }
  }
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

  void publish_idle() {
    if (!idle_for_)
      return;
    unsigned cap = state().cap;
    unsigned cores = limit();
    int pct = idle_for_(cores);
    if (pct < 0)
      pct = 0;
    if (pct > 100)
      pct = 100;
    if (user_.size() < cap) {
      user_.resize(cap);
      idle_.resize(cap);
    }
    std::string body;
    for (unsigned cpu = 0; cpu < cap; cpu++) {
      unsigned add_idle = cpu < cores ? static_cast<unsigned>(pct) * 10 : 0;
      user_[cpu] += 1000 - add_idle;
      idle_[cpu] += add_idle;
      body += "cpu" + std::to_string(cpu) + " " + std::to_string(user_[cpu]) +
              " 0 0 " + std::to_string(idle_[cpu]) + " 0 0 0 0 0 0\n";
    }
    ASSERT_TRUE(live::write_file(stat_, body));
  }

  std::vector<std::string> args_;
  std::vector<char *> argv_;
  std::string dir_, online_, feedback_, side_, stat_;
  std::function<int(unsigned)> idle_for_;
  std::vector<unsigned long long> user_, idle_;
  unsigned baseline_limit_writes_ = 0;
};
#endif