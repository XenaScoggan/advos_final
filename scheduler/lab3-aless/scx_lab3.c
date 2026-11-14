/* SPDX-License-Identifier: GPL-2.0 */
/* Userspace loader for the CS-477 Lab 3 sched_ext fixture. */
#include <assert.h>
#include <libgen.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <bpf/bpf.h>
#include <scx/common.h>

#include "scx_lab3.bpf.skel.h"
#include "stats.h"

#define STAT_COUNT LAB3_STAT_COUNT

static const char help_fmt[] =
	"A scx_simple-derived adaptive-vtime scheduler for CS-477 Lab 3.\n"
	"\n"
	"Usage: %s [-nv] [-s STATS_FILE]\n"
	"\n"
	"  -n            Verify BPF programs without attaching the scheduler\n"
	"  -v            Print libbpf debug messages\n"
	"  -s FILE       Write the public callback counters as JSON\n"
	"  -h            Display this help and exit\n";

static bool verbose;
static bool verify_only;
static const char *stats_file;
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

static void read_stats(struct scx_lab3 *skel, __u64 *totals)
{
	int nr_cpus = libbpf_num_possible_cpus();
	assert(nr_cpus > 0);
	__u64 per_cpu[STAT_COUNT][nr_cpus];
	__u32 index;

	memset(totals, 0, sizeof(totals[0]) * STAT_COUNT);
	for (index = 0; index < STAT_COUNT; ++index) {
		int cpu;

		if (bpf_map_lookup_elem(bpf_map__fd(skel->maps.stats), &index,
					per_cpu[index]) < 0)
			continue;
		for (cpu = 0; cpu < nr_cpus; ++cpu)
			totals[index] += per_cpu[index][cpu];
	}
}

static struct scx_lab3 *open_scheduler(void)
{
	struct scx_lab3 *skel = scx_lab3__open();

	SCX_BUG_ON(!skel, "Could not open scx_lab3");
	skel->struct_ops.lab3_ops->hotplug_seq = scx_hotplug_seq();
	SCX_ENUM_INIT(skel);
	return skel;
}

static void report_stats(struct scx_lab3 *skel)
{
	__u64 totals[STAT_COUNT];
	FILE *stream = stats_file ? fopen(stats_file, "w") : stdout;

	if (!stream)
		return;
	read_stats(skel, totals);
	fprintf(stream,
		"{\"local\":%llu,\"global\":%llu,\"select\":%llu,"
		"\"running\":%llu,\"stopping\":%llu,\"invalid\":%llu,"
		"\"service_ns\":%llu,\"charge_ns\":%llu}\n",
		totals[0], totals[1], totals[2], totals[3], totals[4],
		totals[5], totals[6], totals[7]);
	if (stats_file)
		fclose(stream);
	else
		fflush(stream);
}

int main(int argc, char **argv)
{
	struct scx_lab3 *skel;
	struct bpf_link *link;
	__u64 exit_code;
	int option;

	libbpf_set_print(libbpf_print_fn);
	signal(SIGINT, signal_handler);
	signal(SIGTERM, signal_handler);

	optind = 1;
	skel = open_scheduler();
	while ((option = getopt(argc, argv, "nvhs:")) != -1) {
		switch (option) {
		case 'n':
			verify_only = true;
			break;
		case 'v':
			verbose = true;
			break;
		case 's':
			stats_file = optarg;
			break;
		default:
			fprintf(stderr, help_fmt, basename(argv[0]));
			return option != 'h';
		}
	}

	SCX_OPS_LOAD(skel, lab3_ops, scx_lab3, uei);
	if (verify_only) {
		printf("BPF scheduler programs verified without attachment\n");
		scx_lab3__destroy(skel);
		return 0;
	}
	link = SCX_OPS_ATTACH(skel, lab3_ops, scx_lab3);

	while (!exit_requested && !UEI_EXITED(skel, uei)) {
		report_stats(skel);
		usleep(100000);
	}

	bpf_link__destroy(link);
	report_stats(skel);
	exit_code = UEI_REPORT(skel, uei);
	scx_lab3__destroy(skel);
	return exit_code ? 1 : 0;
}
