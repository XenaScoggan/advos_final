// Shared helpers for the lab3 policy tests (host build, no BPF).
#ifndef LAB3_TEST_SUPPORT_H
#define LAB3_TEST_SUPPORT_H
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>
#include "scheduler_policy.h"

namespace t {

constexpr uint64_t kUs = 1000ULL, kMs = 1000000ULL, kSec = 1000000000ULL;

// Fresh state. We memset first because the policy init functions do not zero
// every field (see InitTest.* in test_load.cc / test_service.cc); in the kernel
// task storage is zero-filled, on the host the stack is not.
inline scheduler_policy_state fresh_state(uint64_t now_ns = 0) {
  scheduler_policy_state s;
  std::memset(&s, 0, sizeof(s));
  scheduler_policy_init(&s, now_ns);
  student_queue_init(&s.queue, 0);
  return s;
}

inline scheduler_policy_placement make_placement(unsigned nr, uint32_t capacity = 1024) {
  scheduler_policy_placement p;
  std::memset(&p, 0, sizeof(p));
  p.nr_cpus = nr;
  p.prev_cpu = 0;
  p.allowed_mask = nr >= 64 ? ~0ULL : ((1ULL << nr) - 1);
  for (unsigned i = 0; i < nr; i++) p.cpus[i].capacity = capacity;
  return p;
}

inline scheduler_policy_observation make_obs(uint32_t demand) {
  scheduler_policy_observation o;
  std::memset(&o, 0, sizeof(o));
  o.demand = demand;
  o.execution = demand;
  return o;
}

// Mirrors the sanity check done in scx_lab3.bpf.c::finish_stopping().
inline bool charge_ok_for_kernel(uint64_t service, uint64_t charge) {
  return charge >= (service + 3) / 4 && charge <= 4 * service;
}

// ---------------------------------------------------------------------------
// Single-CPU virtual-time simulator. It drives the real scheduler_policy_*
// functions in the same order as scx_lab3.bpf.c (enable -> runnable -> running
// -> stopping -> quiescent) so integration tests exercise load + service +
// queue together. Fully deterministic: no wall clock, no threads.
// ---------------------------------------------------------------------------
class Sim {
 public:
  static constexpr uint64_t kSlice = 1 * kMs;       // LAB3_SLICE_NS
  static constexpr uint64_t kForever = ~0ULL;

  struct Task {
    scheduler_policy_state pol;
    uint32_t weight = 100;
    uint64_t burst_ns = kForever;  // CPU time wanted per wakeup (kForever = hog)
    uint64_t sleep_ns = 0;         // sleep between bursts
    // runtime state
    uint64_t remaining = 0, wake_time = 0, last_wake = 0;
    bool sleeping = true, runnable = false, waiting_first_run = false;
    // metrics
    uint64_t ran_ns = 0, bursts = 0;
    std::vector<uint64_t> wake_latency_ns;
    uint32_t last_cpuperf = 0, max_cpuperf = 0;
  };

  int add(uint32_t weight, uint64_t burst_ns = kForever, uint64_t sleep_ns = 0) {
    tasks_.emplace_back();
    Task &k = tasks_.back();
    std::memset(&k.pol, 0, sizeof(k.pol));
    scheduler_policy_init(&k.pol, 0);
    student_queue_init(&k.pol.queue, vtime_now_);  // lab3_enable
    k.weight = weight;
    k.burst_ns = burst_ns;
    k.sleep_ns = sleep_ns;
    k.wake_time = now_;
    return static_cast<int>(tasks_.size() - 1);
  }

  Task &task(int i) { return tasks_[i]; }
  uint64_t now() const { return now_; }
  uint64_t vtime_now() const { return vtime_now_; }
  unsigned invalid() const { return invalid_; }   // harness "INVALID" stat

  void run_for(uint64_t duration_ns) {
    const uint64_t end = now_ + duration_ns;
    while (now_ < end) {
      wake_due();
      Task *next = pick();
      if (!next) {  // idle until the next wakeup
        uint64_t t = earliest_wake();
        if (t == kForever || t >= end) { now_ = end; break; }
        now_ = t;
        continue;
      }
      run_slice(*next);
    }
  }

 private:
  std::vector<Task> tasks_;
  uint64_t now_ = 0, vtime_now_ = 0;
  unsigned invalid_ = 0;

  void wake_due() {
    for (auto &k : tasks_) {
      if (!k.sleeping || k.wake_time > now_) continue;
      // lab3_runnable
      student_queue_wake(&k.pol.queue, vtime_now_);
      scheduler_policy_runnable(&k.pol, k.wake_time);
      k.sleeping = false;
      k.runnable = true;
      k.waiting_first_run = true;
      k.last_wake = k.wake_time;
      k.remaining = k.burst_ns;
    }
  }
  uint64_t earliest_wake() const {
    uint64_t t = kForever;
    for (auto &k : tasks_) if (k.sleeping && k.wake_time < t) t = k.wake_time;
    return t;
  }
  Task *pick() {
    Task *best = nullptr;
    for (auto &k : tasks_) {
      if (!k.runnable) continue;
      if (!best || scheduler_policy_vtime_before(student_queue_position(&k.pol.queue),
                                                  student_queue_position(&best->pol.queue)))
        best = &k;
    }
    return best;
  }
  void run_slice(Task &k) {
    // lab3_running
    if (scheduler_policy_vtime_before(vtime_now_, student_queue_position(&k.pol.queue)))
      vtime_now_ = student_queue_position(&k.pol.queue);
    if (k.waiting_first_run) {
      k.wake_latency_ns.push_back(now_ - k.last_wake);
      k.waiting_first_run = false;
    }
    auto run = scheduler_policy_running(&k.pol, now_);
    if (run.cpuperf > SCHEDULER_POLICY_SCALE) invalid_++;
    k.last_cpuperf = run.cpuperf;
    if (run.cpuperf > k.max_cpuperf) k.max_cpuperf = run.cpuperf;

    uint64_t slice = k.remaining < kSlice ? k.remaining : kSlice;
    now_ += slice;
    k.ran_ns += slice;
    if (k.remaining != kForever) k.remaining -= slice;
    const bool still_runnable = k.remaining > 0;

    // lab3_stopping / finish_stopping
    uint64_t service = scheduler_policy_service(slice, 1024);
    auto act = scheduler_policy_stopping(&k.pol, now_, service, still_runnable);
    if (!act.accepted) { invalid_++; return; }
    uint64_t charge = act.service_charge_ns;
    if (!charge_ok_for_kernel(service, charge)) { invalid_++; charge = service; }
    student_queue_account(&k.pol.queue, service, charge, k.weight, still_runnable);

    if (!still_runnable) {  // lab3_quiescent(SLEEP)
      scheduler_policy_quiescent(&k.pol, now_);
      k.runnable = false;
      k.sleeping = true;
      k.bursts++;
      k.wake_time = now_ + k.sleep_ns;
    }
  }
};

}  // namespace t
#endif