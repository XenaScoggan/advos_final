// Host-level contract of an SLO-aware scheduler's pure decision logic (scheduler/<name>/include/slo_policy.h):
//   u32  slo_classify(const char *comm)                                  which class a task belongs to
//   u32  slo_next_limit(limit, cap, p99_us, slo_us)                      one step of the core controller
//   void slo_assign_cores(online[], nr_cpus, limit, is_slo[])            which CPUs the SLO class owns
// Properties that hold for ANY sound design. Constants that are one design's choice (the 60 %/80 %
// hysteresis band, +-1 core per step...) belong in the scheduler's own tests, not here.
#include <gtest/gtest.h>
#include <algorithm>
#include <cstring>
#include <random>
#include <string>
#include <vector>
#include "slo_policy.h"

namespace {
    u32 cls(const std::string& s) {
        char comm[16] = {0};
        strncpy(comm, s.c_str(), 15);
        return slo_classify(comm);
    }
} // namespace

// ---- classification: the workloads of experiments/slo-aware ---------------------------------------
TEST(SloClassify, LatencyCriticalWorkloadIsTheSloClass) {
  for (const char *n : {"memcached", "mc-worker", "mc-lrumaint", "mc-conn", "mc-"})
    EXPECT_EQ(cls(n), (u32)SLO_CLASS_SLO) << n;
}
TEST(SloClassify, GapbsKernelsAreTheSideLoad) {
  for (const char *n : {"pr", "pr_spmv", "bc", "bfs", "cc", "cc_sv", "sssp", "tc"})
    EXPECT_EQ(cls(n), (u32)SLO_CLASS_SIDE) << n;
}
TEST(SloClassify, EverythingElseIsUnclassified) {
  for (const char *n : {"ssh", "sshd", "perf", "mpstat", "memtier_benchmark", "taskset", "sudo", "stdbuf",
                        "systemd", "kworker/0:1", "rcu_sched", "bash", "python3"})
    EXPECT_EQ(cls(n), (u32)SLO_CLASS_OTHER) << n;
}
TEST(SloClassify, NearMissesAreNotRecognised) {       // exact names, except the mc- prefix
  for (const char *n : {"", "memcachedx", "Memcached", "MEMCACHED", "memcache", "mc", "mcx", "prx", "pr_", "p",
                        "bfs2", "ccsv", " pr", "pr ", "Pr", "tcp", "sssp2"})
    EXPECT_EQ(cls(n), (u32)SLO_CLASS_OTHER) << "'" << n << "'";
}
TEST(SloClassify, IsTotalAndDeterministic) {
  std::mt19937 rng(1);
  for (int i = 0; i < 5000; i++) {
    std::string s;
    for (int k = rng() % 16; k > 0; k--) s += static_cast<char>(33 + rng() % 94);
    u32 c = cls(s);
    ASSERT_LE(c, (u32)SLO_CLASS_SIDE) << s;
    ASSERT_EQ(c, cls(s));
  }
}

// ---- controller ---------------------------------------------------------------------------------
TEST(SloLimit, AlwaysStaysBetweenOneAndTheCap) {
  for (u32 cap = 1; cap <= 16; cap++)
    for (u32 limit = 1; limit <= cap; limit++)
      for (u32 slo : {1u, 100u, 1000u, 100000u, 1000000000u})
        for (u32 p99 : {0u, slo / 10, slo / 2, slo * 7 / 10, slo * 9 / 10, slo, slo * 3, 4000000000u}) {
          u32 next = slo_next_limit(limit, cap, p99, slo);
          ASSERT_GE(next, 1u) << "cap=" << cap << " limit=" << limit << " p99=" << p99 << " slo=" << slo;
          ASSERT_LE(next, cap) << "cap=" << cap << " limit=" << limit << " p99=" << p99 << " slo=" << slo;
        }
}
TEST(SloLimit, ViolationNeverShrinksAndPlentyOfSlackNeverGrows) {
  for (u32 cap = 1; cap <= 16; cap++)
    for (u32 limit = 1; limit <= cap; limit++) {
      EXPECT_GE(slo_next_limit(limit, cap, 1000, 1000), limit) << "p99 == SLO";
      EXPECT_GE(slo_next_limit(limit, cap, 3000, 1000), limit) << "p99 = 3 x SLO";
      EXPECT_LE(slo_next_limit(limit, cap, 100, 1000), limit) << "p99 = 10 % of SLO";
      EXPECT_LE(slo_next_limit(limit, cap, 0, 1000), limit) << "p99 = 0";
    }
}
TEST(SloLimit, IsMonotoneInLatency) {
  for (u32 cap = 2; cap <= 12; cap++)
    for (u32 limit = 1; limit <= cap; limit++) {
      u32 prev = 0;
      for (u32 p99 = 0; p99 <= 3000; p99 += 25) {
        u32 next = slo_next_limit(limit, cap, p99, 1000);
        ASSERT_GE(next, prev) << "a higher latency gave fewer SLO cores: cap=" << cap << " limit=" << limit << " p99=" << p99;
        prev = next;
      }
    }
}
TEST(SloLimit, SustainedViolationReachesTheCapAndSustainedSlackReachesTheFloor) {
  for (u32 cap = 1; cap <= 16; cap++) {
    u32 up = 1, down = cap;
    for (int i = 0; i < 64; i++) { up = slo_next_limit(up, cap, 5000, 1000); down = slo_next_limit(down, cap, 10, 1000); }
    EXPECT_EQ(up, cap);
    EXPECT_EQ(down, 1u);
  }
}
TEST(SloLimit, AnUnknownSloLeavesTheLimitAlone) {
  for (u32 limit = 1; limit <= 8; limit++)
    for (u32 p99 : {0u, 500u, 100000u}) EXPECT_EQ(slo_next_limit(limit, 8, p99, 0), limit);
}

// ---- core assignment -----------------------------------------------------------------------------
namespace {
    std::vector<int> owned(const std::vector<u8> &online, u32 limit) {
      std::vector<u8> is_slo(online.size(), 7);                     // 7 = untouched: every cpu must be written
      slo_assign_cores(online.data(), (u32)online.size(), limit, is_slo.data());
      std::vector<int> cpus;
      for (size_t c = 0; c < is_slo.size(); c++) {
        EXPECT_TRUE(is_slo[c] == 0 || is_slo[c] == 1) << "cpu " << c << " left unwritten";
        if (is_slo[c] == 1) cpus.push_back((int)c);
      }
      return cpus;
    }
}  // namespace

TEST(SloAssign, TheFirstOnlineCpusBelongToTheSloClass) {
  EXPECT_EQ(owned({1, 1, 1, 1, 1, 1, 1, 1}, 3), (std::vector<int>{0, 1, 2}));
  EXPECT_EQ(owned({1, 1, 1, 1}, 4), (std::vector<int>{0, 1, 2, 3}));
}
TEST(SloAssign, OfflineCpusAreSkippedAndNeverOwned) {            // SMT siblings off: cores 0,2,4,6
  EXPECT_EQ(owned({1, 0, 1, 0, 1, 0, 1, 0}, 2), (std::vector<int>{0, 2}));
  EXPECT_EQ(owned({0, 0, 1, 1, 1, 1}, 2), (std::vector<int>{2, 3})) << "cpu 0 and 1 are offline";
}
TEST(SloAssign, LimitIsClampedToAtLeastOneAndAtMostTheOnlineCount) {
  EXPECT_EQ(owned({1, 1, 1, 1}, 0), (std::vector<int>{0}));
  EXPECT_EQ(owned({1, 1, 1, 1}, 100), (std::vector<int>{0, 1, 2, 3}));
  EXPECT_EQ(owned({1, 0, 1, 0}, 100), (std::vector<int>{0, 2}));
}
TEST(SloAssign, NothingOnlineMeansNothingOwned) {
  EXPECT_TRUE(owned({0, 0, 0}, 2).empty());
}