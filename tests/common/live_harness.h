// Header-only harness for LIVE tests: run the real sched_ext scheduler (its userspace loader)
// in the VM, generate load in cgroups, and observe where/how long tasks run.
// Everything here works for ANY sched_ext scheduler; nothing is specific to lab3.
// Paths are parameters so the harness itself can be self-tested against a fake sysfs.
#ifndef LIVE_HARNESS_H
#define LIVE_HARNESS_H
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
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
    
    // Binary of the scheduler's userspace loader: $SCHEDULER_BIN, else the single executable
    // named scx_* (no extension) in <scheduler_dir>/build/ (what the course Makefiles produce).
    inline std::string find_scheduler_binary(const std::string &scheduler_dir) {
      if (const char *e = std::getenv("SCHEDULER_BIN")) return e;
      namespace fs = std::filesystem;
      std::error_code ec;
      for (fs::directory_iterator it(fs::path(scheduler_dir) / "build", ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path &p = it->path();
        if (!it->is_regular_file(ec) || p.has_extension()) continue;
        if (p.filename().string().rfind("scx_", 0) != 0) continue;
        if (access(p.c_str(), X_OK) == 0) return p.string();
      }
      return "";
    }
    
    // ---- the scheduler under test ------------------------------------------------------------
    class Scheduler {
     public:
      explicit Scheduler(std::string binary, std::vector<std::string> args = {},
                         std::string sysfs = "/sys/kernel/sched_ext")
          : binary_(std::move(binary)), args_(std::move(args)), sysfs_(std::move(sysfs)) {}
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
          std::vector<char *> argv{const_cast<char *>(binary_.c_str())};
          for (auto &a : args_) argv.push_back(const_cast<char *>(a.c_str()));
          argv.push_back(nullptr);
          execv(binary_.c_str(), argv.data());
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
    class Workers {   // busy-looping child processes
     public:
      pid_t spawn(const Cgroup *cg = nullptr) {
        pid_t p = fork();
        if (p == 0) { for (;;) { volatile unsigned long x = 0; for (unsigned long i = 0; i < 2000000; i++) x += i; } }
        if (p > 0) { if (cg) cg->add(p); pids_.push_back(p); }
        return p;
      }
      const std::vector<pid_t> &pids() const { return pids_; }
      void kill_all() {
        for (pid_t p : pids_) kill(p, SIGKILL);
        for (pid_t p : pids_) waitpid(p, nullptr, 0);
        pids_.clear();
      }
      ~Workers() { kill_all(); }
     private:
      std::vector<pid_t> pids_;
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