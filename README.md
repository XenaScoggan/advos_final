# advos_final

## setup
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
./setup/vm/install-vm.sh
qemu-img create -f qcow2 ~/code/ubuntu-disk.qcow2 50G

# takes a few mins
./setup/vm/setup-vm.sh
# continue the Ubuntu setup process as usual (remember the username and password you type in)
# when it asks for a reboot, ctrl-a then x to exit (QEMU line in setup/vm/setup-vm.sh still has -cdrom and -boot d, so a reboot will likely start the installer again)
```
5. now run the VM (you only do step 1-4 once per new experiment):
```bash
./setup/vm/run-vm.sh
```
6. login to the VM with the username and password you typed in during the Ubuntu setup process
7. on the REMOTE machine (outside the VM), run:
```bash
./setup/init-remote-to-vm.sh <VM username>
```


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

