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
- CPU-bound/compute intensive workloads