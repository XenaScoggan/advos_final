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
# test everything: <cores> <scheduler>
./experiments/basic/run.sh 4 linux
./experiments/basic/run.sh 4 simple

