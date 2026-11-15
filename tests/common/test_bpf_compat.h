/* Force-included (-include) when compiling host tests of a scheduler written directly for
 * sched_ext, so that a plain-C header shared with its .bpf.c compiles unchanged on the host.
 * It provides the few kernel/BPF names such headers typically use. Add to it as needed, but keep
 * it to names whose meaning is identical on the host (types, simple macros), never helpers that
 * need the kernel (scx_bpf_*, bpf_map_*): those stay in the .bpf.c glue. */
#ifndef HOST_BPF_COMPAT_H
#define HOST_BPF_COMPAT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <linux/types.h> /* __u8 ... __s64, exactly as the system defines them */

typedef uint8_t u8; typedef int8_t s8;
typedef uint16_t u16; typedef int16_t s16;
typedef uint32_t u32; typedef int32_t s32;
typedef uint64_t u64; typedef int64_t s64;

#ifndef __always_inline
#define _always_inline inline __attribute__((always_inline))<
#endif

/* same wraparound-safe comparisons as the kernel's */
#ifndef time_before
#define time_before(a, b) ((int64_t)((uint64_t)(a) - (uint64_t)(b)) < 0)
#define time_after(a, b) time_before(b, a)
#endif
#ifndef SCX_SLICE_DFL
#define SCX_SLICE_DFL (20ULL * 1000 * 1000)   /* 20 ms, as in include/linux/sched/ext.h */
#endif
#ifndef SCX_SLICE_INF
#define SCX_SLICE_INF UINT64_MAX
#endif
#endif