## latency-sensitive: memcached
```bash
sudo systemctl enable --now memcached
sudo systemctl status memcached

echo stats | nc localhost 11211

```

## bandwidth-intensive: gapbs
```bash
cd ~/code/gapbs
./pr -g 10 -n 10

```
