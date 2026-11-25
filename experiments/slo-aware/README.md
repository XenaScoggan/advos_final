## running the experiments
you can create new YAMLs in the `config` folder to run different experiments.
```bash
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_4_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_4_pr.yaml

# custom schedulers
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/simple_4_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/lab3-idhibhat_4_pr.yaml

```

### dyn-1 ablations
```bash
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/full_dyn-1.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/floor-1.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/no-batching.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/no-shed-cooldown.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/rise-every-200ms.yaml

```

> VSCode users: you can download the results from the VM to your local machine by right-clicking on the folder and selecting "Download..."

### trobleshooting
- if you get an error in `memtier.txt` like `<cloudlab_user>@10.0.2.2: Permission denied (publickey).`, try running `setup/init-remote-to-vm.sh <vm_user> <vm_password>` to reset the SSH keys.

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

The runner puts those cores in an exclusive cpuset partition (`root`, so load balancing stays on). linux and dyn-1 share one partition for the whole test set. linux-static gets one partition per workload. perf, mpstat, and the dyn-1 loader stay on the other cores.

### other cores
- memcached client
- workload generator
- perf / monitoring


### TODO:
- other tools? e.g. bpftrace (optional since high overhead)
- make load stress sustained 20s-steps
- make load of shedding policy more evident (shedding too early will be susceptible to bursts)
- refector code: policy use switch-case e.g. use latest p99 or window or expo window
- also show cumu cpu time between sideload and memcached
- gridsearch on policy

```bash
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_8_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_8_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1_8_pr.yaml

.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1_8_bfs.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_8_bfs.yaml

.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_8_prime.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_8_prime.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1_8_prime.yaml
```