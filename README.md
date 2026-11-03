# advos_final

## setup
```bash
./setup.sh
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
sudo ./simple/build/scx_simple 

# test everything: <cores> <scheduler>
./test/run.sh 4 linux
./test/run.sh 4 simple

