// Header-only harness for LIVE tests: run the real sched_ext scheduler (its userspace loader)
// in the VM, generate load in cgroups, and observe where/how long tasks run.
// Everything here works for ANY sched_ext scheduler; nothing is specific to lab3.
// Paths are parameters so the harness itself can be self-tested against a fake sysfs.
#ifndef LIVE_HARNESS_H
#define LIVE_HARNESS_H
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace live {

using Clock = std::chrono::steady_clock;
inline void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
inline Clock::time_point in_seconds(double s) {
  return Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(s));
}

// ---- small file helpers ----------------------------------------------------------------
inline std::string read_file(const std::string &path) {
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  std::string s = ss.str();
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  return s;
}
inline bool write_file(const std::string &path, const std::string &text) {
  std::ofstream f(path);
  if (!f) return false;
  f << text;
  f.flush();
  return static_cast<bool>(f);
}

// "0-3,8-11" -> {0,1,2,3,8,9,10,11}  (format of /sys/devices/system/cpu/possible)
inline std::vector<int> parse_cpu_list(const std::string &s) {
  std::vector<int> out;
  std::stringstream ss(s);
  std::string part;
  while (std::getline(ss, part, ',')) {
    if (part.empty()) continue;
    auto dash = part.find('-');
    int lo = std::atoi(part.c_str());
    int hi = dash == std::string::npos ? lo : std::atoi(part.c_str() + dash + 1);
    for (int c = lo; c <= hi; c++) out.push_back(c);
  }
  return out;
}
inline unsigned nr_possible_cpus(const std::string &path = "/sys/devices/system/cpu/possible") {
  auto v = parse_cpu_list(read_file(path));
  if (v.empty()) return static_cast<unsigned>(std::max(1L, sysconf(_SC_NPROCESSORS_CONF)));
  return static_cast<unsigned>(*std::max_element(v.begin(), v.end()) + 1);
}

// Binary of the scheduler's userspace loader: $SCHEDULER_BIN, else build/scx_<directory name>
// (exactly what experiments/slo-aware/runner/sched_load.py runs), else the first executable
// named scx_* without extension in <scheduler_dir>/build/.
inline std::string find_scheduler_binary(const std::string &scheduler_dir) {
  if (const char *e = std::getenv("SCHEDULER_BIN")) return e;
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path dir(scheduler_dir);
  while (!dir.empty() && dir.filename().empty()) dir = dir.parent_path();   // trailing '/'
  fs::path exact = dir / "build" / ("scx_" + dir.filename().string());
  if (access(exact.c_str(), X_OK) == 0 && fs::is_regular_file(exact, ec)) return exact.string();
  for (fs::directory_iterator it(fs::path(scheduler_dir) / "build", ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path &p = it->path();
    if (!it->is_regular_file(ec) || p.has_extension()) continue;
    if (p.filename().string().rfind("scx_", 0) != 0) continue;
    if (access(p.c_str(), X_OK) == 0) return p.string();
  }
  return "";
}

// Run a command to completion, capturing stdout+stderr. For short-lived invocations (-h, -n).
struct RunResult { int exit_code = -1; bool timed_out = false; std::string output; };
inline RunResult run_capture(const std::vector<std::string> &argv, double timeout_s = 20.0) {
  RunResult r;
  int fds[2];
  if (pipe(fds) != 0) return r;
  pid_t pid = fork();
  if (pid < 0) { close(fds[0]); close(fds[1]); return r; }
  if (pid == 0) {
    dup2(fds[1], 1); dup2(fds[1], 2); close(fds[0]); close(fds[1]);
    std::vector<char *> a;
    for (auto &x : argv) a.push_back(const_cast<char *>(x.c_str()));
    a.push_back(nullptr);
    execvp(a[0], a.data());
    _exit(127);
  }
  close(fds[1]);
  auto deadline = in_seconds(timeout_s);
  char buf[4096];
  for (;;) {
    int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count());
    if (left <= 0) { r.timed_out = true; kill(pid, SIGKILL); break; }
    struct pollfd p = {fds[0], POLLIN, 0};
    if (poll(&p, 1, left) <= 0) continue;
    ssize_t n = read(fds[0], buf, sizeof buf);
    if (n <= 0) break;
    r.output.append(buf, static_cast<size_t>(n));
  }
  close(fds[0]);
  int st = 0;
  waitpid(pid, &st, 0);
  r.exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
  return r;
}

// Does a loader's -h text advertise option -<c>? ("  -n   Verify..." yes, "non-negative" no.)
inline bool help_mentions_flag(const std::string &help, char c) {
  for (size_t i = 0; i + 1 < help.size(); i++) {
    if (help[i] != '-' || help[i + 1] != c) continue;
    bool before = i == 0 || help[i - 1] == ' ' || help[i - 1] == '[' || help[i - 1] == '\t' || help[i - 1] == '\n';
    bool after = i + 2 >= help.size() || help[i + 2] == ' ' || help[i + 2] == ',' || help[i + 2] == ']' ||
                 help[i + 2] == '\t' || help[i + 2] == '\n';
    if (before && after) return true;
  }
  return false;
}

// "slo_runnable=3 slo_cpus=0,2,4 slo_limit=3 p99_us=0" -> {slo_runnable:3, slo_cpus:"0,2,4", ...}
// This is the stdout format of the sched_ext loaders (one line per second) that the experiment
// scripts parse (see experiments/slo-aware/data/plot_cpus.py).
inline std::map<std::string, std::string> parse_report(const std::string &line) {
  std::map<std::string, std::string> kv;
  std::istringstream is(line);
  std::string tok;
  while (is >> tok) {
    auto eq = tok.find('=');
    if (eq != std::string::npos && eq > 0) kv[tok.substr(0, eq)] = tok.substr(eq + 1);
  }
  return kv;
}
// All report lines of a log that carry `key=`, oldest first.
inline std::vector<std::map<std::string, std::string>> reports_with(const std::string &log, const std::string &key) {
  std::vector<std::map<std::string, std::string>> out;
  std::istringstream is(log);
  std::string line;
  while (std::getline(is, line))
    if (line.find(key + "=") != std::string::npos) out.push_back(parse_report(line));
  return out;
}
// "0,2,4" -> 3 ; "-" (none) or "" -> 0
inline size_t count_cpu_csv(const std::string &v) { return v == "-" ? 0 : parse_cpu_list(v).size(); }
inline unsigned nr_online_cpus() {
  auto v = parse_cpu_list(read_file("/sys/devices/system/cpu/online"));
  return v.empty() ? static_cast<unsigned>(std::max(1L, sysconf(_SC_NPROCESSORS_ONLN))) : static_cast<unsigned>(v.size());
}
// What memtier does in the experiments: publish "seq p99_us slo_us" atomically.
inline bool write_feedback(const std::string &path, unsigned seq, unsigned p99_us, unsigned slo_us) {
  std::string tmp = path + ".tmp";
  if (!write_file(tmp, std::to_string(seq) + " " + std::to_string(p99_us) + " " + std::to_string(slo_us) + "\n")) return false;
  return std::rename(tmp.c_str(), path.c_str()) == 0;
}

// ---- the scheduler under test ------------------------------------------------------------
class Scheduler {
 public:
  // `launcher` is an optional command prefix, e.g. {"taskset","-c","0"}.
  explicit Scheduler(std::string binary, std::vector<std::string> args = {},
                     std::string sysfs = "/sys/kernel/sched_ext", std::vector<std::string> launcher = {})
      : binary_(std::move(binary)), args_(std::move(args)), sysfs_(std::move(sysfs)),
        launcher_(std::move(launcher)) {}
  ~Scheduler() { stop(3.0); }
  Scheduler(const Scheduler &) = delete;
  Scheduler &operator=(const Scheduler &) = delete;

  // Launch the loader and wait until the kernel reports "enabled". On failure reason() says why
  // (never started, exited early with its log, or never reached "enabled").
  bool start(double timeout_s = 10.0) {
    if (access(binary_.c_str(), X_OK) != 0) { reason_ = "not an executable file: " + binary_; return false; }
    char tmpl[] = "/tmp/live-XXXXXX";
    if (!mkdtemp(tmpl)) { reason_ = "mkdtemp failed"; return false; }
    log_path_ = std::string(tmpl) + "/scheduler.log";
    pid_ = fork();
    if (pid_ < 0) { reason_ = "fork failed"; return false; }
    if (pid_ == 0) {
      int fd = open(log_path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); }
      std::vector<char *> argv;
      for (auto &l : launcher_) argv.push_back(const_cast<char *>(l.c_str()));
      argv.push_back(const_cast<char *>(binary_.c_str()));
      for (auto &a : args_) argv.push_back(const_cast<char *>(a.c_str()));
      argv.push_back(nullptr);
      execvp(argv[0], argv.data());
      _exit(127);
    }
    auto deadline = in_seconds(timeout_s);
    while (Clock::now() < deadline) {
      int st = 0;
      if (waitpid(pid_, &st, WNOHANG) == pid_) {
        pid_ = -1;
        reason_ = "scheduler exited before attaching (" + describe(st) + ")\n" + log_tail();
        return false;
      }
      if (state() == "enabled") return true;
      sleep_ms(20);
    }
    reason_ = "state never became 'enabled' (last value: '" + state() + "')\n" + log_tail();
    stop(2.0);
    return false;
  }

  // SIGINT (what the loaders handle), escalate to SIGKILL. Returns the exit code (128+sig if killed).
  int stop(double timeout_s = 10.0) {
    if (pid_ < 0) return last_exit_;
    kill(pid_, SIGINT);
    auto deadline = in_seconds(timeout_s);
    int st = 0;
    while (true) {
      pid_t r = waitpid(pid_, &st, WNOHANG);
      if (r == pid_) break;
      if (Clock::now() >= deadline) { kill(pid_, SIGKILL); waitpid(pid_, &st, 0); break; }
      sleep_ms(20);
    }
    pid_ = -1;
    last_exit_ = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    return last_exit_;
  }

  bool alive() {
    if (pid_ < 0) return false;
    int st = 0;
    if (waitpid(pid_, &st, WNOHANG) == pid_) {
      pid_ = -1;
      last_exit_ = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
      return false;
    }
    return true;
  }
  std::string state() const { return read_file(sysfs_ + "/state"); }
  std::string ops() const { return read_file(sysfs_ + "/root/ops"); }
  bool wait_for_state(const std::string &want, double timeout_s) const {
    auto deadline = in_seconds(timeout_s);
    while (Clock::now() < deadline) { if (state() == want) return true; sleep_ms(20); }
    return state() == want;
  }
  const std::string &reason() const { return reason_; }
  std::string log() const { return read_file(log_path_); }
  std::string log_tail(size_t max = 1500) const {
    std::string s = read_file(log_path_);
    return s.size() > max ? s.substr(s.size() - max) : s;
  }

 private:
  static std::string describe(int st) {
    return WIFEXITED(st) ? "exit status " + std::to_string(WEXITSTATUS(st))
                         : "killed by signal " + std::to_string(WTERMSIG(st));
  }
  std::string binary_;
  std::vector<std::string> args_;
  std::string sysfs_, log_path_, reason_;
  std::vector<std::string> launcher_;
  pid_t pid_ = -1;
  int last_exit_ = -1;
};

// ---- cgroup v2 -----------------------------------------------------------------------------
class Cgroup {
 public:
  explicit Cgroup(std::string path) : path_(std::move(path)) {}
  ~Cgroup() { if (created_) rmdir(path_.c_str()); }   // only removes what this object created
  bool create() {
    if (mkdir(path_.c_str(), 0755) == 0) { created_ = true; return true; }
    struct stat sb;
    return errno == EEXIST && stat(path_.c_str(), &sb) == 0 && S_ISDIR(sb.st_mode);
  }
  bool add(pid_t pid) const { return write_file(path_ + "/cgroup.procs", std::to_string(pid)); }
  const std::string &path() const { return path_; }
 private:
  std::string path_;
  bool created_ = false;
};

// ---- load generation and observation ---------------------------------------------------------
class Workers {   // busy-looping child processes, optionally with a chosen comm
 public:
  pid_t spawn(const Cgroup *cg = nullptr) { return spawn_named("", cg); }
  // The child sets its own comm (prctl PR_SET_NAME, 15 chars max): how comm-based schedulers such as
  // dyn-1 recognise "memcached" or "pr" tasks. rename() changes it later, from the parent.
  pid_t spawn_named(const std::string &comm, const Cgroup *cg = nullptr) {
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t p = fork();
    if (p == 0) {
      close(fds[1]);
      fcntl(fds[0], F_SETFL, O_NONBLOCK);
      if (!comm.empty()) prctl(PR_SET_NAME, comm.c_str(), 0, 0, 0);
      for (;;) {
        volatile unsigned long x = 0;
        for (unsigned long i = 0; i < 2000000; i++) x += i;
        char buf[32];
        ssize_t n = read(fds[0], buf, sizeof buf - 1);
        if (n > 0) {
          buf[n] = 0;
          for (ssize_t k = 0; k < n; k++) if (buf[k] == '\n') buf[k] = 0;
          prctl(PR_SET_NAME, buf, 0, 0, 0);
        }
      }
    }
    close(fds[0]);
    if (p < 0) { close(fds[1]); return p; }
    if (cg) cg->add(p);
    pids_.push_back(p);
    cmd_fds_.push_back(fds[1]);
    return p;
  }
  bool rename(pid_t pid, const std::string &comm) {
    for (size_t i = 0; i < pids_.size(); i++)
      if (pids_[i] == pid) { std::string m = comm + "\n"; return write(cmd_fds_[i], m.c_str(), m.size()) > 0; }
    return false;
  }
  const std::vector<pid_t> &pids() const { return pids_; }
  void kill_all() {
    for (pid_t p : pids_) kill(p, SIGKILL);
    for (pid_t p : pids_) waitpid(p, nullptr, 0);
    for (int fd : cmd_fds_) close(fd);
    pids_.clear();
    cmd_fds_.clear();
  }
  ~Workers() { kill_all(); }
 private:
  std::vector<pid_t> pids_;
  std::vector<int> cmd_fds_;
};

// A task that sleeps a fixed period and measures how late it wakes up: a stand-in for a
// latency-critical thread such as a memcached worker. The overshoot (timer expiry -> running again)
// is the wake-up latency the scheduler is responsible for.
class LatencyProbe {
 public:
  explicit LatencyProbe(std::string comm = "") : comm_(std::move(comm)) {}
  ~LatencyProbe() { stop(); if (shm_) munmap(shm_, sizeof(Shm)); }
  bool start(const Cgroup *cg = nullptr, unsigned period_us = 1000) {
    void *m = mmap(nullptr, sizeof(Shm), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return false;
    shm_ = static_cast<Shm *>(m);
    shm_->n.store(0);
    pid_ = fork();
    if (pid_ == 0) {
      if (!comm_.empty()) prctl(PR_SET_NAME, comm_.c_str(), 0, 0, 0);
      struct timespec req = {0, static_cast<long>(period_us) * 1000L};
      for (;;) {
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        nanosleep(&req, nullptr);
        clock_gettime(CLOCK_MONOTONIC, &b);
        int64_t dt = (b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec) - static_cast<int64_t>(period_us) * 1000;
        uint32_t idx = shm_->n.fetch_add(1);
        if (idx < kMax) shm_->lat_us[idx] = static_cast<uint32_t>((dt < 0 ? 0 : dt) / 1000);
      }
    }
    if (pid_ < 0) return false;
    if (cg) cg->add(pid_);
    return true;
  }
  void stop() { if (pid_ > 0) { kill(pid_, SIGKILL); waitpid(pid_, nullptr, 0); pid_ = -1; } }
  pid_t pid() const { return pid_; }
  size_t count() const { return shm_ ? std::min<size_t>(shm_->n.load(), kMax) : 0; }
  void discard_samples() { if (shm_) shm_->n.store(0); }         // e.g. after the settling time
  std::vector<uint32_t> samples_us() const {
    return shm_ ? std::vector<uint32_t>(shm_->lat_us, shm_->lat_us + count()) : std::vector<uint32_t>{};
  }
  static uint32_t percentile(std::vector<uint32_t> v, double pct) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    size_t i = std::min(v.size() - 1, static_cast<size_t>(pct / 100.0 * static_cast<double>(v.size())));
    return v[i];
  }
 private:
  static constexpr uint32_t kMax = 400000;
  struct Shm { std::atomic<uint32_t> n; uint32_t lat_us[kMax]; };
  std::string comm_;
  Shm *shm_ = nullptr;
  pid_t pid_ = -1;
};

// Fields of /proc/<pid>/stat after the "(comm)" part: f[0] is field 3, so field N is f[N-3].
inline bool proc_stat_fields(pid_t pid, std::vector<std::string> &f) {
  std::string s = read_file("/proc/" + std::to_string(pid) + "/stat");
  auto rp = s.rfind(')');
  if (rp == std::string::npos || rp + 2 > s.size()) return false;
  std::istringstream is(s.substr(rp + 2));
  std::string tok;
  f.clear();
  while (is >> tok) f.push_back(tok);
  return f.size() > 36;
}
inline int cpu_of(pid_t pid) {                    // CPU the task last ran on (field 39)
  std::vector<std::string> f;
  return proc_stat_fields(pid, f) ? std::atoi(f[36].c_str()) : -1;
}
inline uint64_t runtime_ns(pid_t pid) {           // CPU time consumed; schedstat, else utime+stime
  std::string s = read_file("/proc/" + std::to_string(pid) + "/schedstat");
  if (!s.empty()) return std::strtoull(s.c_str(), nullptr, 10);
  std::vector<std::string> f;
  if (!proc_stat_fields(pid, f)) return 0;
  uint64_t ticks = std::strtoull(f[11].c_str(), nullptr, 10) + std::strtoull(f[12].c_str(), nullptr, 10);
  return ticks * (1000000000ULL / static_cast<uint64_t>(sysconf(_SC_CLK_TCK)));
}
// CPUs each task was seen on, sampled every interval_ms during duration_ms.
inline std::map<pid_t, std::set<int>> sample_cpus(const std::vector<pid_t> &pids, int duration_ms,
                                                  int interval_ms = 10) {
  std::map<pid_t, std::set<int>> seen;
  for (int t = 0; t < duration_ms; t += interval_ms) {
    for (pid_t p : pids) { int c = cpu_of(p); if (c >= 0) seen[p].insert(c); }
    sleep_ms(interval_ms);
  }
  return seen;
}

}  // namespace live
#endif