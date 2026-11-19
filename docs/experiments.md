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

dyn-1, 8 cores, suite `2026-11-19-13h37`. Same columns.

| sideload | L2 misses per 1,000 instructions | L1 misses per 1,000 instructions | L2 misses / L1 misses | instructions per cycle |
|---|---|---|---|---|
| pr | 151 | 212 | 0.72 | 1.06 |
| pr_spmv | 148 | 208 | 0.71 | 1.08 |
| cc_sv | 105 | 142 | 0.74 | 0.82 |
| sssp | 99 | 125 | 0.80 | 0.70 |
| bc | 77 | 81 | 0.95 | 0.50 |
| cc | 17 | 34 | 0.49 | 0.57 |
| bfs | 12 | 58 | 0.20 | 0.66 |
| tc | 6 | 12 | 0.46 | 0.74 |
| matrixprod | 0.15 | 211 | 0.00 | 1.15 |
| prime | 0.05 | 0.10 | 0.49 | 2.76 |

PageRank is memory-bound because 72% of L1 misses are also L2 misses and it has frequent L2 misses: 151 L2 misses per 1,000 instructions (1 in every 7 instructions).