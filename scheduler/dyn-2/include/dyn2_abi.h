/* SPDX-License-Identifier: GPL-2.0 */
/**
 * @file dyn2_abi.h
 * @brief Map value types shared by the dyn-2 BPF scheduler and its loader.
 *
 * A libbpf skeleton exports the BPF object's rodata but not the value types of its maps, so
 * both sides include this header to agree on the layout. @c __u32 / @c __u64 come from
 * vmlinux.h in the BPF build and from <linux/types.h> in the loader.
 *
 * @warning Both sides read and write these structs as raw bytes: any change to a field's
 *          order or size must be made here, never in only one side.
 */
#ifndef DYN2_ABI_H
#define DYN2_ABI_H

/**
 * @brief Value of the @c slo_guard map: the latest memtier latency sample.
 *
 * Written by the loader from the @c -f feedback file, read by the BPF controller as its p99
 * safety net (see dyn2_ctrl_step()). A field of 0 means "no value".
 */
struct slo_guard_val {
    __u32 p99_us; /**< Latest memtier p99 latency, us; 0 = no sample yet. */
    __u32 slo_us; /**< Latency SLO, us; 0 = no SLO known, which turns the p99 guard off. */
};

/**
 * @brief Value of the @c ctrl_report map: what the controller did in its last period.
 *
 * Written by the BPF controller at the end of each period, read by the loader to print its
 * periodic report line.
 */
struct ctrl_report_val {
  __u64 delay_avg_ns; /**< Mean run-queue delay of memcached tasks over the period, ns. */
  __u64 periods;      /**< Number of controller periods run since the scheduler attached. */
  __u32 n;            /**< Cores memcached owns after this period's decision. */
  __u32 util_pct;     /**< Memcached utilisation of its cores over the period, 0..100. */
  __u32 lend;         /**< 1 if idle memcached cores may be lent to the side load, else 0. */
  __u32 pad;          /**< Unused; keeps the struct a multiple of 8 bytes. */
};

#endif