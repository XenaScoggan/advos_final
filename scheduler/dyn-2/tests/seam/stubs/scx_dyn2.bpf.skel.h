/* Test stand-in for the skeleton bpftool generates from scx_dyn2.bpf.o. The fds match the fake
 * maps in loader_seam.c; the rodata fields are every DYN2_RODATA variable of the BPF side. */
#ifndef SEAM_SCX_DYN2_SKEL_H
#define SEAM_SCX_DYN2_SKEL_H
#include <bpf/bpf.h>

struct scx_dyn2_ops { __u64 hotplug_seq; };
struct scx_dyn2__rodata {
    __u32 batch_on;
    __u64 batch_ns;
    __u32 slo_floor;
    __u32 slo_cap;
    __u64 ctrl_period_ns;
    __u64 ctrl_delay_hi_ns;
    __u64 ctrl_delay_lo_ns;
    __u32 ctrl_util_hi_pct;
    __u32 ctrl_util_lo_pct;
    __u32 ctrl_calm_periods;
    __u32 borrow_on;
    __u64 borrow_slice_ns;
};
struct scx_dyn2 {
    struct scx_dyn2__rodata *rodata;
    struct { struct scx_dyn2_ops* dyn_ops; } struct_ops;
    struct {
        struct bpf_map *slo_limit, *runnable, *cpu_class, *stats, *slo_guard, *ctrl_report;
    } maps;
    int uei;
};
struct scx_dyn2* scx_dyn2__open(void);
void scx_dyn2__destroy(struct scx_dyn2* skel);
#endif