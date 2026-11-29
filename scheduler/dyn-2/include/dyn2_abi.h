/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Map values shared by the BPF scheduler and the loader. A skeleton exports rodata but not map
 * value types, so both sides include this. __u32 / __u64 come from vmlinux.h (BPF) and
 * <linux/types.h> (loader).
 */
#ifndef DYN2_ABI_H
#define DYN2_ABI_H

/* slo_guard: latest memtier sample, written by the loader. 0 = none. */
struct slo_guard_val {
    __u32 p99_us;
    __u32 slo_us;
};

/* ctrl_report: the controller's last period, read by the loader's report line. */
struct ctrl_report_val {
  __u64 delay_avg_ns;
  __u64 periods;
  __u32 n;
  __u32 util_pct;
  __u32 lend;
  __u32 pad;
};

#endif