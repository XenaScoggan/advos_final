# advos_final

## setup
1. Create a SSH key for github access, follow [ssh.md](./docs/ssh.md).
2. First, get CloudLab node running, follow [cloudlab.md](./docs/cloudlab.md). 
3. ssh into the node and run this:
```bash
# install git and gh
sudo apt update
sudo apt install -y git gh 

# github access
gh auth login --hostname github.com --web --scopes repo,workflow,admin:org
gh auth setup-git
gh extension install foundation50/gh-student

# clone repo into CloudLab node
mkdir -p ~/code
cd ~/code
gh repo clone XenaScoggan/advos_final
```
3. run setup script:
```bash
cd ~/code/advos_final
./setup/init-remote.sh
# select python interpreter as the one in ./.venv/bin/python

cat /sys/kernel/sched_ext/state
# which scheduler is running
cat /sys/kernel/sched_ext/root/ops
# diagnostic counters
cat /sys/kernel/sched_ext/root/events
```



## testing schedulers

### basic testing
Use schbench for latency percentiles and more targeted tracing (bpftrace) when you need to investigate why latency changed.
```bash
# test everything: <cores> <scheduler>
./experiments/basic/run.sh 4 linux
./experiments/basic/run.sh 4 simple

