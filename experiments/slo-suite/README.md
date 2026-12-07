## running the slo-suite
run all different sideloads and schedulers in 1 command
```bash
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/default.yaml
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/linux_static_dyn_8.yaml
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/linux_static_dyn_8_all.yaml

# break-slo
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/break_slo_8.yaml

# throughput
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/linux_static_dyn_8_quick.yaml
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/linux_static_dyn_8.yaml

# ablation
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/dyn-1_ablation.yaml
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/dyn-1_no_p99.yaml
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/dyn-1_no_p99_throughput.yaml
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/bigbursts.yaml


# .venv/bin/python experiments/slo-suite/plot_graphs.py <folder_name>
.venv/bin/python experiments/slo-suite/plot_graphs.py 2026-12-01-00h13


# dyn-1 policy grid (one run per combination of the lists under gridsearch)
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/gridsearch_dyn-1.yaml
.venv/bin/python experiments/slo-suite/data/plot_gridsearch.py experiments/slo-suite/results/2026-12-01-01h34
```
