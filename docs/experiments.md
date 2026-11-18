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