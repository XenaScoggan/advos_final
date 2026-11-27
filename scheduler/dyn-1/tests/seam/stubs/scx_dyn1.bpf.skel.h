/* Test stand-in for the skeleton bpftool generates from scx_dyn1.bpf.o. The fds match the fake
 * maps in loader_seam.c. */
#ifndef SEAM_SCX_DYN1_SKEL_H
#define SEAM_SCX_DYN1_SKEL_H
#include <bpf/bpf.h>

struct scx_dyn1_ops { __u64 hotplug_seq; };
struct scx_dyn1__rodata { __u32 batch_on; __u64 batch_ns; __u32 slo_floor; };
struct scx_dyn1 {
    struct scx_dyn1__rodata *rodata;
    struct { struct scx_dyn1_ops* dyn_ops; } struct_ops;
    struct {
        struct bpf_map *slo_limit, *runnable, *cpu_class, *stats;
    } maps;
    int uei;
};
struct scx_dyn1* scx_dyn1__open(void);
void scx_dyn1__destroy(struct scx_dyn1* skel);
#endif