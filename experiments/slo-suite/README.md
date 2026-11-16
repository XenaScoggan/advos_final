## running the slo-suite
run all different sideloads and schedulers in 1 command
```bash
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/default.yaml
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/linux_static_dyn_8.yaml
.venv/bin/python experiments/slo-suite/main.py --config experiments/slo-suite/config/all_scheds_8_pr.yaml

# .venv/bin/python experiments/slo-suite/plot_graphs.py <folder_name>
.venv/bin/python experiments/slo-suite/plot_graphs.py 2026-11-11-16h17m23
```
