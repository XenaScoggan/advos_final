# Schedulers
> everything (scheduling algo, policies, number of threads for each workload) is fair play as long as the resource under test is EQUAL across all the experiments.

## Linux EEVDF (linux)
The cores under test are shared between the memcached server and the GAPBS sideload. The EEVDF scheduler is responsible for allocating the cores to the two workloads.
![Linux EEVDF](./imgs/linux.png)

## Linux EEVDF + taskset (linux-static)
Unlike the Linux EEVDF scheduler, the cores under test are not shared between the memcached server and the GAPBS side load. The `taskset` command is used to pin the memcached server and the GAPBS sideload separately. This reduces contention between the two workloads, which means less cache pollution, CPU migrations, and context switches.
![Linux EEVDF + taskset](./imgs/linux-static.png)

### Other Schedulers
You can read them in their respective folders in the `scheduler/` folder.
- [dyn-1](../scheduler/dyn-1/README.md)
- [dyn-2](../scheduler/dyn-2/README.md)