// dyn-2 opts in to the SLO contract (tests/common/live_slo_contract.cc).
// Step 1 still runs dyn-1's policy, so the flags are dyn-1's:
//   - classes told apart by task comm (memcached / mc-*  vs  pr, bfs, ...), no cgroup;
//   - cores are partitioned (SLO and side load never share one);
//   - dynamic: the -f feedback file resizes the SLO set, the loader reports slo_cpus= slo_limit=.
// When borrowing lands (step 4), set partition_cores = false: side tasks then run on idle
// memcached cores on purpose. When the in-kernel controller lands (step 3) and -f becomes only a
// safety net, re-check whether the C2 controller contract still applies before keeping dynamic.
#pragma once
#include "slo_traits_default.h"

struct Traits : slo::DefaultTraits {
    static constexpr bool partition_cores = true;
    static constexpr bool dynamic = true;
};