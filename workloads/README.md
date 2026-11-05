## latency-sensitive: memcached
```bash
sudo systemctl enable --now memcached
# starts memcached server (listens on port 11211)
sudo systemctl start memcached
sudo systemctl status memcached

echo stats | nc localhost 11211

```

## bandwidth-intensive: GAPBS
```bash
cd ~/code/gapbs
./pr -g 10 -n 10

```

## CPU allocation
### test cores
Memcached server and GAPBS compete for CPU resources
- memcached server
- GAPBS e.g. PageRank

### other cores
- memcached client
- workload generator
- perf / monitoring


### TODO:
- output memtier
- add perf counters
- python graph
