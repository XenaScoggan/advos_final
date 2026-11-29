/* Test stand-in for <bpf/bpf.h> + the few libbpf calls scx_dyn2.c makes. The maps live in memory
 * (see loader_seam.c); nothing here touches the kernel. */
#ifndef SEAM_BPF_BPF_H
#define SEAM_BPF_BPF_H
#include <linux/types.h>
#include <stdarg.h>
#include <stddef.h>

enum libbpf_print_level { LIBBPF_WARN, LIBBPF_INFO, LIBBPF_DEBUG };
typedef int (*libbpf_print_fn_t)(enum libbpf_print_level level, const char* format, va_list args);
static inline libbpf_print_fn_t libbpf_set_print(libbpf_print_fn_t fn) { return fn; }

struct bpf_map { int fd; };
struct bpf_link;
static inline int bpf_map__fd(const struct bpf_map* map) { return map->fd; };

#define BPF_ANY 0
/* implemented by the seam (loader_seam.c) */
int seam_possible_cpus_value(void);
int seam_map_update(int fd, const void *key, const void *value);
int seam_map_lookup(int fd, const void *key, void *value);
int seam_link_destroyed(void);
static inline int libbpf_num_possible_cpus(void) { return seam_possible_cpus_value(); }
static inline int bpf_map_update_elem(int fd, const void *key, const void *value, __u64 flags) {
  (void)flags;
  return seam_map_update(fd, key, value);
}
static inline int bpf_map_lookup_elem(int fd, const void *key, void *value) { return seam_map_lookup(fd, key, value); }
static inline int bpf_link__destroy(struct bpf_link *link) { (void)link; return seam_link_destroyed(); }

#endif