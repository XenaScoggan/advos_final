/* Test stand-in for the skeleton bpftool generates from scx_dyn2.bpf.o. The fds match the fake
 * maps in loader_seam.c. */
#ifndef SEAM_SCX_DYN2_SKEL_H
#define SEAM_SCX_DYN2_SKEL_H
#include <bpf/bpf.h>

struct scx_dyn2_ops { __u64 hotplug_seq; };
struct scx_dyn2 {
    struct { struct scx_dyn2_ops* dyn_ops; } struct_ops;
    struct {
        struct bpf_map *slo_limit, *slo_floor, *runnable, *cpu_class, *stats;
    } maps;
    int uei;
};
struct scx_dyn2* scx_dyn2__open(void);
void scx_dyn2__destroy(struct scx_dyn2* skel);
#endif