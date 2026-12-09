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
# The experiment loader runs build/scx_<scheduler directory name>.
BIN := $(OUT)/scx_$(notdir $(CURDIR))
# Running kernel is 7.0; its BTF has no sub_attach/sub_detach/sub_cgroup_id.
# The 7.1 headers still expect those members so SCX_OPS_OPEN can clear them.
VMLINUX_LOCAL := $(OUT)/vmlinux.h
BPF_OBJ := $(OUT)/scx_lab3.bpf.o
SKEL := $(OUT)/scx_lab3.bpf.skel.h
POLICY := $(abspath include/scheduler_policy.h)
POLICY_HEADERS := $(wildcard include/*.h include/lab3/*.h)

SYS_INCLUDES := $(shell $(CLANG) -v -E - </dev/null 2>&1 \
	| sed -n '/<...> search starts here:/,/End of search list./{ s| \(/.*\)|-idirafter \1|p }')

BPF_CFLAGS := -g -O2 -target bpf -D__TARGET_ARCH_$(ARCH) -mlittle-endian \
	-I$(OUT) -I$(abspath include) -I$(SCX_INC) -I$(SCX_INC)/bpf-compat -I$(SCX_GENINC) \
	-I$(LINUX_SRC)/tools/include/uapi -I$(LINUX_SRC)/include \
	-DLAB3_POLICY_HEADER=\"$(POLICY)\" \
	$(SYS_INCLUDES) \
	-Wall -Wno-compare-distinct-pointer-types -Wno-microsoft-anon-tag \
	-fms-extensions -mcpu=v3

CFLAGS := -g -O2 -Wall -I$(SCX_INC) -I$(SCX_GENINC) -I$(OUT)
LDFLAGS := -lelf -lz -lpthread

.PHONY: all clean kernel-headers

all: $(BIN)

# One sched_ext build produces vmlinux.h, libbpf, and bpftool together.
kernel-headers: $(VMLINUX_H)

$(VMLINUX_H):
	$(MAKE) -C $(SCX_DIR) VMLINUX_BTF=/sys/kernel/btf/vmlinux $@

# sched_ext_ops gained these fields in 7.1, ahead of cpu_online and name.
$(VMLINUX_LOCAL): $(VMLINUX_H) patch_vmlinux.py | kernel-headers $(OUT)
	python3 patch_vmlinux.py $(VMLINUX_H) $@

$(BPF_OBJ): scx_lab3.bpf.c $(VMLINUX_LOCAL) $(POLICY_HEADERS) | $(OUT)
	$(CLANG) $(BPF_CFLAGS) -c $< -o $@

$(SKEL): $(BPF_OBJ) | kernel-headers
	$(BPFTOOL) gen object $(OUT)/scx_lab3.bpf.linked1.o $<
	$(BPFTOOL) gen object $(OUT)/scx_lab3.bpf.linked2.o $(OUT)/scx_lab3.bpf.linked1.o
	$(BPFTOOL) gen object $(OUT)/scx_lab3.bpf.linked3.o $(OUT)/scx_lab3.bpf.linked2.o
	$(BPFTOOL) gen skeleton $(OUT)/scx_lab3.bpf.linked3.o name scx_lab3 > $@

$(BIN): scx_lab3.c $(SKEL) | kernel-headers
	$(CC) $(CFLAGS) -o $@ scx_lab3.c $(LIBBPF) $(LDFLAGS)

$(OUT):
	mkdir -p $(OUT)

clean:
	rm -rf $(OUT)
