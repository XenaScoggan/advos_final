// Describes HOW a given scheduler tells the latency-critical class from the side load, so that the
// design-independent SLO contract (live_slo_contract.cc) can run on it. A scheduler opts in with
// scheduler/<name>/tests/slo_traits.h:
//
//     #include "slo_traits_default.h"
//     struct Traits : slo::DefaultTraits { static constexpr bool dynamic = true; };
//
// Defaults match the workloads of experiments/slo-aware (memcached = SLO, GAPBS "pr" = side load).
#ifndef SLO_TRAITS_DEFAULT_H
#define SLO_TRAITS_DEFAULT_H
#include <string>
#include <vector>

namespace slo {

    struct DefaultTraits {
        // comm-based classification (dyn-1): the kernel comm of each class
        static std::string slo_comm() { return "memcached"; }   // also matched: mc-*
        static std::string side_comm() { return "pr"; }         // GAPBS: pr pr_spmv bc bfs cc cc_sv sssp tc
        static std::string other_comm() { return "othertask"; } // anything else (ssh, perf, mpstat...)
        // cgroup-based classification (custom_static): a cgroup v2 path for the side load, nullptr if unused
        static const char* side_cgroup() { return nullptr; }
        // extra loader arguments for the generic SLO tests (none by default)
        static std::vector<std::string> loader_args() { return {}; }
        // the scheduler never lets SLO and side-load tasks share a CPU (a partition)
        static constexpr bool partitions_cores = true;
        // the scheduler resizes the SLO partition from the "-f FILE" feedback ("seq p99_us slo_us")
        static constexpr bool dynamic = false;
    };
} // namespace slo

#endif