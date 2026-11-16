/* SPDX-License-Identifier: GPL-2.0 */
/* Userspace loader for the dyn-1 two-class scheduler. */
#include <assert.h>
#include <libgen.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <bpf/bpf.h>
#include <scx/common.h>

#include "scx_dyn1.bpf.skel.h"

#define MAX_CPUS 64
#define CLASS_NR 3
#define STAT_NR 4

static const char help_fmt[] =
	"Bare-bones SLO / side-load scheduler.\n"
	"\n"
	"Memcached (comm memcached or mc-*) and GAPBS (comm pr, pr_spmv, bc, bfs, cc,\n"
	"cc_sv, sssp, tc) are kept on separate cores. The first N online CPUs are\n"
	"given to memcached, where N is the number of runnable memcached tasks.\n"
	"Offline SMT siblings are skipped, and at least two online CPUs stay reserved.\n"
	"\n"
	"Usage: %s [-nv]\n"
	"\n"
	"  -n            Verify BPF programs without attaching the scheduler\n"
	"  -v            Print libbpf debug messages\n"
	"  -h            Display this help and exit\n";

static bool verbose;
static bool verify_only;
static volatile int exit_requested;

static int libbpf_print_fn(enum libbpf_print_level level, const char *format,
			   va_list args)
{
	if (level == LIBBPF_DEBUG && !verbose)
		return 0;
	return vfprintf(stderr, format, args);
}

static void signal_handler(int signo)
{
	(void)signo;
	exit_requested = 1;
}

static void read_stats(struct scx_dyn1 *skel, __u64 *totals)
{
	int nr_cpus = libbpf_num_possible_cpus();
	__u64 per_cpu[STAT_NR][nr_cpus];
	__u32 index;

	assert(nr_cpus > 0);
	memset(totals, 0, sizeof(totals[0]) * STAT_NR);
	for (index = 0; index < STAT_NR; ++index) {
		int cpu;

		if (bpf_map_lookup_elem(bpf_map__fd(skel->maps.stats), &index,
					per_cpu[index]) < 0)
			continue;
		for (cpu = 0; cpu < nr_cpus; ++cpu)
			totals[index] += per_cpu[index][cpu];
	}
}

static struct scx_dyn1 *open_scheduler(void)
{
	struct scx_dyn1 *skel = scx_dyn1__open();

	SCX_BUG_ON(!skel, "Could not open scx_dyn1");
	skel->struct_ops.dyn_ops->hotplug_seq = scx_hotplug_seq();
	SCX_ENUM_INIT(skel);
	return skel;
}

static void report(struct scx_dyn1 *skel)
{
	__u32 runnable[CLASS_NR] = {0};
	__u32 class, cpu;
	__u64 totals[STAT_NR];
	char slo[MAX_CPUS * 4] = {0};
	int len = 0;

	for (class = 0; class < CLASS_NR; ++class)
		bpf_map_lookup_elem(bpf_map__fd(skel->maps.runnable), &class,
				    &runnable[class]);
	read_stats(skel, totals);
	for (cpu = 0; cpu < MAX_CPUS; ++cpu) {
		__u32 owner = 0;

		if (bpf_map_lookup_elem(bpf_map__fd(skel->maps.cpu_class), &cpu,
					&owner) < 0)
			break;
		if (owner == 1 && len < (int)sizeof(slo) - 4)
			len += snprintf(slo + len, sizeof(slo) - len, "%s%u",
					len ? "," : "", cpu);
	}
	printf("slo_runnable=%u side_runnable=%u other_runnable=%u "
	       "slo_cpus=%s enq_slo=%llu enq_side=%llu enq_other=%llu local=%llu\n",
	       runnable[1], runnable[2], runnable[0], len ? slo : "-",
	       totals[1], totals[2], totals[0], totals[3]);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	struct scx_dyn1 *skel;
	struct bpf_link *link = NULL;
	__u64 exit_code;
	int option;

	libbpf_set_print(libbpf_print_fn);
	signal(SIGINT, signal_handler);
	signal(SIGTERM, signal_handler);

	optind = 1;
	skel = open_scheduler();
	while ((option = getopt(argc, argv, "nvh")) != -1) {
		switch (option) {
		case 'n':
			verify_only = true;
			break;
		case 'v':
			verbose = true;
			break;
		default:
			fprintf(stderr, help_fmt, basename(argv[0]));
			return option != 'h';
		}
	}

	SCX_OPS_LOAD(skel, dyn_ops, scx_dyn1, uei);
	if (verify_only) {
		printf("BPF scheduler programs verified without attachment\n");
		scx_dyn1__destroy(skel);
		return 0;
	}
	link = SCX_OPS_ATTACH(skel, dyn_ops, scx_dyn1);

	while (!exit_requested && !UEI_EXITED(skel, uei)) {
		report(skel);
		sleep(1);
	}

	bpf_link__destroy(link);
	report(skel);
	exit_code = UEI_REPORT(skel, uei);
	scx_dyn1__destroy(skel);
	return exit_code ? 1 : 0;
}
