# Build this out-of-tree scheduler against the course kernel's sched_ext headers.
LINUX_SRC ?= $(HOME)/code/linux
SCX_DIR := $(abspath $(LINUX_SRC))/tools/sched_ext
SCX_INC := $(SCX_DIR)/include
SCX_BUILD := $(SCX_DIR)/build
SCX_GENINC := $(SCX_BUILD)/include
VMLINUX_H := $(SCX_GENINC)/vmlinux.h
BPFTOOL := $(SCX_BUILD)/sbin/bpftool
LIBBPF := $(SCX_BUILD)/obj/libbpf/libbpf.a

ARCH := $(shell uname -m | sed 's/x86_64/x86/;s/aarch64/arm64/')
CLANG ?= clang
CC ?= gcc

OUT := build
# Running kernel is 7.0; its BTF has no sub_attach/sub_detach/sub_cgroup_id.
# The 7.1 headers still expect those members so SCX_OPS_OPEN can clear them.
VMLINUX_LOCAL := $(OUT)/vmlinux.h
BPF_OBJ := $(OUT)/scx_custom_static.bpf.o
SKEL := $(OUT)/scx_custom_static.bpf.skel.h
BIN := $(OUT)/scx_custom_static

SYS_INCLUDES := $(shell $(CLANG) -v -E - </dev/null 2>&1 \
	| sed -n '/<...> search starts here:/,/End of search list./{ s| \(/.*\)|-idirafter \1|p }')

BPF_CFLAGS := -g -O2 -target bpf -D__TARGET_ARCH_$(ARCH) -mlittle-endian \
	-I$(OUT) -I$(SCX_INC) -I$(SCX_INC)/bpf-compat -I$(SCX_GENINC) \
	-I$(LINUX_SRC)/tools/include/uapi -I$(LINUX_SRC)/include \
	$(SYS_INCLUDES) \
	-Wall -Wno-compare-distinct-pointer-types -Wno-microsoft-anon-tag \
	-fms-extensions -mcpu=v3

CFLAGS := -g -O2 -Wall -I$(SCX_INC) -I$(SCX_GENINC) -I$(OUT)
LDFLAGS := -lelf -lz -lpthread

.PHONY: all clean kernel-headers

all: $(BIN)

# One sched_ext build produces vmlinux.h, libbpf, and bpftool together.
# This file is a normal prerequisite of the local header, so it needs its own rule.
# An order-only kernel-headers dependency is not enough when the file is missing.
kernel-headers: $(VMLINUX_H)

$(VMLINUX_H):
	$(MAKE) -C $(SCX_DIR) VMLINUX_BTF=/sys/kernel/btf/vmlinux $@

# sched_ext_ops gained these fields in 7.1, ahead of cpu_online and name.
$(VMLINUX_LOCAL): $(VMLINUX_H) patch_vmlinux.py | kernel-headers $(OUT)
	python3 patch_vmlinux.py $(VMLINUX_H) $@

$(BPF_OBJ): scx_custom_static.bpf.c $(VMLINUX_LOCAL) | $(OUT)
	$(CLANG) $(BPF_CFLAGS) -c $< -o $@

$(SKEL): $(BPF_OBJ) | kernel-headers
	$(BPFTOOL) gen object $(OUT)/scx_custom_static.bpf.linked1.o $<
	$(BPFTOOL) gen object $(OUT)/scx_custom_static.bpf.linked2.o $(OUT)/scx_custom_static.bpf.linked1.o
	$(BPFTOOL) gen object $(OUT)/scx_custom_static.bpf.linked3.o $(OUT)/scx_custom_static.bpf.linked2.o
	$(BPFTOOL) gen skeleton $(OUT)/scx_custom_static.bpf.linked3.o name scx_custom_static > $@

$(BIN): scx_custom_static.c $(SKEL) | kernel-headers
	$(CC) $(CFLAGS) -o $@ scx_custom_static.c $(LIBBPF) $(LDFLAGS)

$(OUT):
	mkdir -p $(OUT)

clean:
	rm -rf $(OUT)
