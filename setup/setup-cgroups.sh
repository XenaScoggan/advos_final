#!/bin/bash
set -e
mkdir -p /sys/fs/cgroup/lc /sys/fs/cgroup/be


#UNTESTED: creates cgroup directories, to differentiate LC and BE tasks
#see https://man7.org/linux/man-pages/man7/cgroups.7.html

#run memcached, set the process id into the cgroup lc by adding it to the procs file

#to add the PID of the lc workload:
#sh -c '  echo $$ > /sys/fs/cgroup/lc/cgroup.procs  &&  exec memcached -t 16 -u nobody  '


#to create a be workload, use pagerank with a very large tree, then same call as above
#git clone https://github.com/sbeamer/gapbs.git
#cd gapbs
#make
#make converter
#./converter -g 26 -k 16 -b kron26.sg
#sudo sh -c 'echo $$ > /sys/fs/cgroup/be/cgroup.procs && \ OMP_NUM_THREADS=32 exec ./pr -f kron26.sg -n 100'


#cgroups, for more info: https://man7.org/linux/man-pages/man7/cgroups.7.html


