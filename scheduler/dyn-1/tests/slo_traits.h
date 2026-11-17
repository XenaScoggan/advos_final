// dyn-1 opts in to the SLO contract (tests/common/live_slo_contract.cc):
//   - classes are told apart by task comm (memcached / mc-*  vs  pr, bfs, ...), no cgroup;
//   - it partitions cores (SLO and side load never share one);
//   - it is dynamic: the -f feedback file resizes the SLO set, the loader reports slo_cpus= slo_limit=.
#pragma once
#include "slo_traits_default.h"

struct Traits : slo::DefaultTraits {
    static constexpr bool partition_cores = true;
    static constexpr bool dynamic = true;
};