// Shared fixture for the tests that drive the REAL scx_dyn2.bpf.c against the fake kernel (seam/bpf_seam.h).
#ifndef DYN2_BPF_FIXTURE_H
#define DYN2_BPF_FIXTURE_H
#include <gtest/gtest.h>
#include <algorithm>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>
extern "C"{
#include "bpf_seam.h"
}

namespace dyn2test {
constexpr uint64_t kUs = 1000ULL;
constexpr uint64_t kMs = 1000000ULL;
constexpr uint64_t kPeriod = 1 * kMs;      // DYN2_PERIOD_NS
constexpr uint64_t kBorrowSlice = 200 * kUs;
constexpr uint64_t kSlice = 1 * kMs;       // DYN_SLICE_NS
constexpr uint64_t kWakeup = SEAM_ENQ_WAKEUP;

inline uint64_t cpus(std::initializer_list<int> l) { uint64_t m = 0; for (int c : l) m |= 1ULL << c; return m; }
inline uint64_t first(unsigned n) { return n >= 64 ? ~0ULL : (1ULL << n) - 1; }
inline std::vector<int> slo_cpus(unsigned nr) {
  std::vector<int> v;
  for (unsigned c = 0; c < nr; c++) if (bseam_cpu_class(c) == SEAM_CLASS_SLO) v.push_back((int)c);
  return v;
}
inline std::vector<task_struct *> local(unsigned cpu) {
  std::vector<task_struct *> v(512);
  v.resize(std::min(512u, bseam_local(cpu, v.data(), 512)));
  return v;
}
}  // namespace dyn2test

// An 8-CPU machine, all online, floor 2, cap 8, borrowing on with a 200 us slice, default controller.
// The clock starts at 1 s so that 0 never looks like "no timestamp".
class Dyn2Kernel : public ::testing::Test {
 protected:
  void SetUp() override { boot(); }
  void boot(unsigned nr = 8, uint64_t online = dyn2test::first(8), uint32_t floor = 2, uint32_t cap = 8,
            uint32_t borrow = 1) {
    bseam_reset(nr, online);
    bseam_set_maps(0, floor);
    bseam_set_cap(cap);
    bseam_set_borrow(borrow, dyn2test::kBorrowSlice);
    configure();
    now_ = 1000 * dyn2test::kMs;
    bseam_set_now(now_);
    ASSERT_EQ(bseam_init(), 0);
    bseam_clear_kicks();   // attach labels every CPU (one preempt kick each): count from here
  }
  virtual void configure() {}
  // `p` is queued as the kernel would: classified by runnable first (idempotent for an already
  // runnable task, so it also stands for a task put back after its slice), then enqueue.
  void enqueue(task_struct *p, uint64_t flags) {
    bseam_runnable(p);
    bseam_enqueue_on(p, flags);
  }
  task_struct *task(const char *comm, int32_t cpu = 0, uint64_t allowed = dyn2test::first(8)) {
    tasks_.emplace_back(new task_struct);
    task_struct *p = tasks_.back().get();
    bseam_task_init(p, (int)tasks_.size(), comm, cpu, allowed);
    EXPECT_EQ(bseam_init_task(p), 0);
    p->scx.slice = dyn2test::kSlice;
    return p;
  }
  void advance(uint64_t ns) { now_ += ns; bseam_set_now(now_); }
  // A memcached (or any) task waits `wait_ns` from its wake-up, then runs `run_ns` on `cpu` and sleeps.
  void wake_run_sleep(task_struct *p, int32_t cpu, uint64_t wait_ns, uint64_t run_ns) {
    bseam_runnable(p);
    advance(wait_ns);
    p->cpu = cpu;
    bseam_running(p);
    advance(run_ns);
    bseam_stopping(p, false);
    bseam_quiescent(p);
  }
  // One controller period: the timer fires, as the kernel would after DYN2_PERIOD_NS.
  uint32_t period() {
    EXPECT_EQ(bseam_fire_timer(), 0);
    return bseam_limit();
  }
  void TearDown() override { EXPECT_EQ(bseam_cpumask_balance(), 0) << "a get_*_cpumask() was never put back"; }

  uint64_t now_ = 0;
  std::vector<std::unique_ptr<task_struct>> tasks_;
};

#endif