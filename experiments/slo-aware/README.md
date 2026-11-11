## running the experiments
you can create new YAMLs in the `config` folder to run different experiments.
```bash
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_4.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_4.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/simple_4.yaml
```

> VSCode users: you can download the results from the VM to your local machine by right-clicking on the folder and selecting "Download..."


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
- linux EEVDF but pin cores mode
- sideloads metrics + plots e.g. throughput, latency, etc. 
- more perf events?
- more variety of sideloads: make it test scheduler's ability to generalize dynamic workload patterns (more yaml testing gapbs w/ diff configs)
- aggregate runner and plotter for the above (all-rounder test)
- other tools? e.g. bpftrace (optional since high overhead)
