# Environment Setup
- cloudlab c6525-25g node (memtier here)
- run VM inside (scheduler, memcached, GAPBS, monitoring, experiment runner)

# Workloads
## SLO-sensitive: memcached
it's good

## Lower-priority sideloads 
### GAPBS
- PageRank for memory-bound/cache intensive workloads

### stress-ng
> why not SPEC? We have only 2 weeks left. It requires license application and the setup is a 7GB ISO image. Too much hassle.

for CPU-bound/compute intensive workloads
- `prime`: integer factorization
- `matrixprod`: fp compute

dyn-1, 4 cores, suite `2026-11-19-12h52`. An L2 miss is a request that leaves the core toward the L3.

| sideload | L2 misses per 1,000 instructions | L1 misses per 1,000 instructions | L2 misses / L1 misses | instructions per cycle |
|---|---|---|---|---|
| pr | 149 | 209 | 0.71 | 1.10 |
| pr_spmv | 146 | 206 | 0.71 | 1.12 |
| cc_sv | 103 | 139 | 0.74 | 0.82 |
| sssp | 97 | 124 | 0.78 | 0.78 |
| bc | 71 | 80 | 0.88 | 0.58 |
| cc | 17 | 34 | 0.48 | 0.61 |
| bfs | 12 | 58 | 0.20 | 0.70 |
| tc | 5 | 12 | 0.42 | 0.75 |
| matrixprod | 0.22 | 209 | 0.00 | 1.14 |
| prime | 0.06 | 0.16 | 0.40 | 2.72 |