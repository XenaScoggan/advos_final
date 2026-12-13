## running the experiments
you can create new YAMLs in the `config` folder to run different experiments.
```bash
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_4_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_4_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/heracles_8_pr.yaml

# custom schedulers
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/simple_4_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/lab3-idhibhat_4_pr.yaml

```

### dyn-1 ablations
```bash
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/cooldown_3s.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/cooldown_3s_burst.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/floor_1_bigbursts.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/floor_2.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/full_dyn-1_bigbursts.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/full_dyn-1_burst.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/full_dyn-1.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/no_p99.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/no_util.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/no_util_burst.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/rise_every_200ms.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/rise_every_50ms.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1-ablation/rise_every_200ms_bigbursts.yaml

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

## memcached client aka memtier_benchmark (every core after the test set, except the last)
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
SMT is turned off, then online CPUs are split in order:

1. The first `experiment.cores` CPUs are the cores under test. Memcached and the sideload stay there, in an exclusive cpuset (`root`, so load balancing stays on). linux and dyn-1 share one partition. linux-static gets one partition per workload.
2. Every remaining CPU except the last is memtier only, in its own exclusive cpuset.
3. The last CPU runs perf, mpstat, the scheduler loader, and ordinary OS work.

Memcached, the sideload, memtier, perf, and mpstat all run on this machine. Memtier talks to memcached at `127.0.0.1`. A virtio NIC is pinned only when this process is actually inside a guest.


### TODO:
- other tools? e.g. bpftrace (optional since high overhead)
- gridsearch on policy (find high throughput that doesnt violate the slo)

```bash
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_8_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_8_pr.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1_8_pr.yaml

.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1_8_bfs.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_8_bfs.yaml

.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_8_prime.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux-static_8_prime.yaml
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1_8_prime.yaml

# test slo
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/linux_8_test_slo.yaml

# break slo
.venv/bin/python experiments/slo-aware/main.py --config experiments/slo-aware/config/dyn-1_8_prime_steps.yaml

```