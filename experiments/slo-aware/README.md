## TLDR; running the experiment
```bash
.venv/bin/python experiments/slo-aware/main.py 4 linux --config experiments/slo-aware/config/default.yaml
```


## memcached server (SLO-sensitive workload on tested CPU cores)
```bash
sudo systemctl enable --now memcached
# starts memcached server (listens on port 11211)
sudo systemctl start memcached
sudo systemctl status memcached
echo stats | nc localhost 11211
```

## memcached client aka memtier_benchmark (on HOST machine)
```bash
# see all options in memtier_benchmark
~/code/memtier_benchmark/memtier_benchmark --help
```

## GAPBS (low-priority workload on tested CPU cores)
```bash
cd ~/code/gapbs
./pr -g 10 -n 10

```

## CPU allocation
### test cores
Memcached server and GAPBS compete for CPU resources
- memcached server
- GAPBS e.g. PageRank

### other cores
- memcached client
- workload generator
- perf / monitoring


### TODO:
- output memtier
- add perf counters
- python graph
