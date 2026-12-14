# advos_final
![setup](./docs/imgs/setup.png)

## Results preview
![results](./docs/imgs/p99-steady-rate.png)
![results](./docs/imgs/sideload-throughput.png)
![results](./docs/imgs/overlay-0ms.png)
![results](./docs/imgs/cpu-util-dyn-1.png)


## setup remote node
1. Create a SSH key for github access, follow [ssh.md](./docs/ssh.md).
2. Get CloudLab node running, follow [cloudlab.md](./docs/cloudlab.md). 
3. clone this repo on your LOCAL machine, cd into the root dir and run:
```bash
# e.g. ./setup/init-local-to-remote.sh john@ms0626.utah.cloudlab.us
# the node name is found on the experiment's page (https://www.cloudlab.us/user-dashboard.php#experiments, then click on your experiment)
./setup/init-local-to-remote.sh <cloudlab username>@<node name>.utah.cloudlab.us
# this moves the keys and initial setup script to the remote server
```
3. ssh into the node and run this:
```bash
# e.g. ~/init.sh "John Doe" email@example.com (your github email)
~/init.sh "John Doe" email
```
4. Change working dir into `~/code`. Now, we'll install dependencies.
```bash
cd ~/code/advos_final
./setup/setup.sh
```
5. The node's image doens't have `CONFIG_SCHED_CLASS_EXT=y`, so we'll reboot a new kernel with it.
```bash
sudo apt install linux-generic-hwe-24.04
# should see CONFIG_SCHED_CLASS_EXT=y
grep -H CONFIG_SCHED_CLASS_EXT /boot/config-*
sudo reboot
```
6. from root dir of repo, copy the `.env.template` to `.env`
7. clone and compile linux kernel:
```bash
./setup/kernel/init-kernel-headers.sh
./setup/kernel/download-kernel.sh
# populate .env, then run this
# compile starts from /boot/config-$(uname -r), enables sched_ext, and keeps BTF
./setup/kernel/compile-kernel.sh
# installs modules, builds the initramfs, and reboots into that kernel
# ./setup/kernel/install-kernel.sh
```
8. code intellisense for IDE users:
```bash
./setup/install-extensions.sh
```
- press `cmd+shift+p` to open the command palette
- `Python: Select Interpreter` and enter interpreter path as `./.venv/bin/python`
- `clangd: Restart language server` after you compile the scheduler code
9. compile the scheduler code:
```bash
cd ~/code/advos_final/scheduler/simple
make
# can run `bear -- make` to generate a compile_commands.json file for clangd intellisense
```


## testing schedulers
Scheduler design and experiment details are in [schedulers.md](./docs/schedulers.md).
```bash
# check if the custom scheduler is loaded, disabled = EEVDF
cat /sys/kernel/sched_ext/state
# which scheduler is running, only works if the custom scheduler is loaded
cat /sys/kernel/sched_ext/root/ops
# diagnostic counters, only works if the custom scheduler is loaded
cat /sys/kernel/sched_ext/root/events
```

### basic testing
Use schbench for latency percentiles and more targeted tracing (bpftrace) when you need to investigate why latency changed.
```bash
# test everything: <cores> <scheduler>
./experiments/basic/run.sh 4 linux
./experiments/basic/run.sh 4 simple
```

### SLO-aware testing
go to [experiments/slo-aware/README.md](./experiments/slo-aware/README.md) for more details.

