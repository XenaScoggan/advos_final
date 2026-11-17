## running the experiments
you can create new YAMLs in the `config` folder to run different experiments.
```bash
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_4_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_4_pr.yaml

# custom schedulers
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/simple_4_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/lab3-idhibhat_4_pr.yaml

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

### other cores
- memcached client
- workload generator
- perf / monitoring


### TODO:
- make it overcommitted: CPU b/w of both jobs > available CPUs
- make load so that it rises so much the static can't win
- taskset does NOT guarantee that the task gets those CPUs exclusively.
- other tools? e.g. bpftrace (optional since high overhead)
- make runner align end of scheduler after everything

- dynamic runs of gapbs (many runs w/ varying threads to help dynamic scheduler)

```bash
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_8_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_8_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1_8_pr.yaml

.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1_8_bfs.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_8_bfs.yaml

```