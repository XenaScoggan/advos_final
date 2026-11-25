/* Test stand-in for <scx/common.h>: only what scx_dyn2.c uses. */
#ifndef SEAM_SCX_COMMON_H
#define SEAM_SCX_COMMON_H
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <linux/types.h>
#include <bpf/bpf.h>

/* The real header provides the kernel-style typedefs too (dyn2_controller.h uses them). */
typedef __u8 u8;
typedef __u16 u16;
typedef __u32 u32;
typedef __u64 u64;
typedef __s32 s32;
typedef __s64 s64;

#define SCX_BUG_ON(cond, fmt, ...)                                     \
  do {                                                                 \
    if (cond) { fprintf(stderr, fmt "\n", ##__VA_ARGS__); abort(); }   \
  } while (0)
#define SCX_ENUM_INIT(skel) do { (void)(skel); } while (0)
static inline __u64 scx_hotplug_seq(void) { return 0; }

int seam_note_load(void);
struct bpf_link *seam_note_attach(void);
int seam_loop_should_exit(void);
#define SCX_OPS_LOAD(skel, ops, name, uei) do { (void)(skel); seam_note_load(); } while (0)
#define SCX_OPS_ATTACH(skel, ops, name) (seam_note_attach())
#define UEI_EXITED(skel, uei) (seam_loop_should_exit())
#define UEI_REPORT(skel, uei) ((__u64)0)
#endif