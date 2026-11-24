// dyn-2 opts in to the SLO contract (tests/common/live_slo_contract.cc):
//   - classes are told apart by task comm (memcached / mc-*  vs  pr, bfs, ...), no cgroup;
//   - it does NOT partition cores: idle memcached cores are lent to the side load (step 4), so the
//     "never share a core" check does not apply. (The field is partitions_cores, with an s: that is
//     the name live_slo_contract.cc reads.)
//   - it is not "dynamic" in the contract's sense: the contract drives the core count through the
//     -f p99 file alone, while dyn-2 decides from memcached's queueing delay and uses -f only as a
//     safety net. dyn-2's own host tests cover its controller instead.
#pragma once
#include "slo_traits_default.h"

struct Traits : slo::DefaultTraits {
    static constexpr bool partitions_cores = false;
    static constexpr bool dynamic = false;
};