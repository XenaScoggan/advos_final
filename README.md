# advos_final

## setup remote node and VM inside it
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
4. Now, we'll create a VM inside this node:
```bash
cd ~/code/advos_final
./setup/setup.sh
./setup/vm/install-vm.sh
qemu-img create -f qcow2 ~/code/ubuntu-disk.qcow2 50G

# takes a few mins
./setup/vm/setup-vm.sh
# continue the Ubuntu setup process as usual (remember the username and password you type in) + install openssh-server
# when it asks for a reboot, ctrl-a then x to exit (QEMU line in setup/vm/setup-vm.sh still has -cdrom and -boot d, so a reboot will likely start the installer again)
```
5. now run the VM (you only do step 1-4 once per new experiment):
```bash
./setup/vm/run-vm.sh
```
6. login to the VM with the username and password you typed in during the Ubuntu setup process
7. on the REMOTE machine (outside the VM), run:
```bash
./setup/init-remote-to-vm.sh <VM username> <VM password>
```
8. you can also open a new ssh into using `ssh -p 2222 <username>@localhost`
9. for IDE users, you can put this on your local machine's `~/.ssh/config` to ssh into the remote node and the VM inside the remote node from your local machine:
```
Host cloudlab-node
  HostName <node name>.utah.cloudlab.us
  User <cloudlab username>
  IdentityFile ~/.ssh/cloudlab

Host cloudlab-vm
    HostName localhost
    User <VM username>
    Port 2222
    ProxyJump cloudlab-node
```

> if the ssh to vm says something like "IT IS POSSIBLE THAT SOMEONE IS DOING SOMETHING NASTY!", you can remove the old host key with: `ssh-keygen -R '[localhost]:2222'`

10. Inside the VM, run:
```bash
# e.g. ~/init.sh "John Doe" email@example.com (your github email)
~/init.sh "John Doe" email@example.com
```
11. Change working dir into `~/code`. This is the main directory that contains the project repo and the linux repo we're going to clone in next steps.
12. install dependencies and create python venv for repo:
```bash
cd ~/code/advos_final
./setup/setup.sh
```
13. from root dir of repo, copy the `.env.template` to `.env`
14. clone and compile linux kernel:
```bash
./setup/kernel/init-kernel-headers.sh
./setup/kernel/download-kernel.sh
# populate .env, then run this
# compile starts from /boot/config-$(uname -r), enables sched_ext, and keeps BTF
./setup/kernel/compile-kernel.sh
# installs modules, builds the initramfs, and reboots into that kernel
./setup/kernel/install-kernel.sh
```

```bash

sudo apt install linux-generic-hwe-24.04
# should see CONFIG_SCHED_CLASS_EXT=y
grep -H CONFIG_SCHED_CLASS_EXT /boot/config-*
sudo reboot
```

15. code intellisense for IDE users: 
- press `cmd+shift+p` to open the command palette
- `Python: Select Interpreter` and enter interpreter path as `./.venv/bin/python`
- `clangd: Restart language server` after you compile the scheduler code
16. compile the scheduler code:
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
