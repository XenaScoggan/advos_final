/* SPDX-License-Identifier: GPL-2.0 */
/* Public, bounded transport and workloads; expected results stay in the caller. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_WORKERS 32
static pid_t scheduler_pid = -1;
static const char *scheduler_path = "/scx_lab3";
static int kmsg = -1;
static unsigned warnings;
static void json_string(const char *value)
{
	putchar('"');
	for (; *value; value++) {
		unsigned char ch = *value;
		if (ch == '"' || ch == '\\')
			putchar('\\');
		if (ch < 32)
			printf("\\u%04x", ch);
		else
			putchar(ch);
	}
	putchar('"');
}
static uint64_t ns(clockid_t clock)
{
	struct timespec now;
	if (clock_gettime(clock, &now))
		_exit(91);
	return (uint64_t)now.tv_sec * 1000000000ULL + now.tv_nsec;
}
static bool text_file(const char *path, char *buffer, size_t length)
{
	int fd = open(path, O_RDONLY);
	ssize_t count;
	if (fd < 0)
		return false;
	count = read(fd, buffer, length - 1);
	close(fd);
	if (count < 0)
		return false;
	buffer[count] = 0;
	return true;
}
static bool active(void)
{
	char state[64], name[64];
	return text_file("/sys/kernel/sched_ext/state", state, sizeof(state)) &&
	       !strcmp(state, "enabled\n") &&
	       text_file("/sys/kernel/sched_ext/root/ops", name,
			 sizeof(name)) &&
	       !strcmp(name, "lab3\n");
}
static void drain_log(void)
{
	char line[8192];
	ssize_t count;
	if (kmsg < 0)
		return;
	while ((count = read(kmsg, line, sizeof(line) - 1)) > 0) {
		line[count] = 0;
		if (strstr(line, "WARNING:") || strstr(line, "BUG:") ||
		    strstr(line, "Oops:") || strstr(line, "soft lockup") ||
		    strstr(line, "Kernel panic"))
			warnings++;
	}
}
static pid_t launch(bool verify)
{
	pid_t pid = fork();
	if (!pid) {
		int fd = open("/tmp/lab3-loader.log",
			      O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (fd < 0)
			_exit(92);
		dup2(fd, STDOUT_FILENO);
		dup2(fd, STDERR_FILENO);
		close(fd);
		if (verify)
			execl(scheduler_path, scheduler_path, "-n",
			      (char *)NULL);
		else
			execl(scheduler_path, scheduler_path, "-s",
			      "/tmp/lab3-stats.json", (char *)NULL);
		_exit(127);
	}
	return pid;
}
static int wait_bounded(pid_t pid, unsigned milliseconds)
{
	int status;
	uint64_t limit = ns(CLOCK_MONOTONIC) + milliseconds * 1000000ULL;
	while (ns(CLOCK_MONOTONIC) < limit) {
		pid_t result = waitpid(pid, &status, WNOHANG);
		if (result == pid)
			return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
		if (result < 0)
			return 129;
		usleep(10000);
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	return 124;
}
static int stop_scheduler(void)
{
	int code = 0;
	if (scheduler_pid > 0) {
		kill(scheduler_pid, SIGTERM);
		code = wait_bounded(scheduler_pid, 3000);
		scheduler_pid = -1;
	}
	return code;
}
struct worker {
	uint64_t cpu_ns, bursts, max_gap_ns;
	unsigned affinity_errors;
};
static void worker_run(struct worker *out, unsigned index, unsigned duration,
		       unsigned burst, unsigned sleep_us, unsigned mode,
		       unsigned nr_cpus, uint64_t begin)
{
	cpu_set_t allowed;
	unsigned phase = 0;
	uint64_t end = begin + duration * 1000000ULL, last = begin;
	uint64_t initial_cpu = ns(CLOCK_PROCESS_CPUTIME_ID);
	volatile unsigned value = index + 1;
	CPU_ZERO(&allowed);
	if (mode == 1 || mode == 3)
		CPU_SET(index % nr_cpus, &allowed);
	else if (mode == 2) {
		CPU_SET(0, &allowed);
		CPU_SET(nr_cpus - 1, &allowed);
	} else {
		for (unsigned cpu = 0; cpu < nr_cpus; cpu++)
			CPU_SET(cpu, &allowed);
	}
	if (sched_setaffinity(0, sizeof(allowed), &allowed))
		_exit(93);
	while (ns(CLOCK_MONOTONIC) < begin)
		usleep(100);
	while (ns(CLOCK_MONOTONIC) < end) {
		uint64_t now = ns(CLOCK_MONOTONIC),
			 start_cpu = ns(CLOCK_PROCESS_CPUTIME_ID);
		if (now - last > out->max_gap_ns)
			out->max_gap_ns = now - last;
		if (mode == 3 && !phase && now > begin + duration * 500000ULL) {
			CPU_ZERO(&allowed);
			CPU_SET((index + 1) % nr_cpus, &allowed);
			if (sched_setaffinity(0, sizeof(allowed), &allowed))
				_exit(94);
			phase = 1;
		}
		do {
			for (unsigned step = 0; step < 128; step++)
				value = value * 1664525U + 1013904223U;
			int cpu = sched_getcpu();
			if (cpu < 0 || !CPU_ISSET(cpu, &allowed))
				out->affinity_errors++;
		} while (ns(CLOCK_PROCESS_CPUTIME_ID) - start_cpu <
				 burst * 1000ULL &&
			 ns(CLOCK_MONOTONIC) < end);
		out->bursts++;
		last = ns(CLOCK_MONOTONIC);
		if (sleep_us) {
			struct timespec delay = {
				.tv_sec = sleep_us / 1000000,
				.tv_nsec = (sleep_us % 1000000) * 1000
			};
			nanosleep(&delay, NULL);
		}
	}
	out->cpu_ns = ns(CLOCK_PROCESS_CPUTIME_ID) - initial_cpu;
	_exit(0);
}
static void workload(unsigned count, unsigned duration, unsigned burst,
		     unsigned sleep_us, unsigned mode)
{
	struct worker *shared;
	pid_t children[MAX_WORKERS];
	unsigned started = 0, completed = 0, errors = 0, progressed = 0;
	unsigned nr_cpus = (unsigned)sysconf(_SC_NPROCESSORS_ONLN);
	bool stayed_active = active();
	uint64_t begin = ns(CLOCK_MONOTONIC) + 10000000ULL;
	shared = mmap(NULL, sizeof(*shared) * count, PROT_READ | PROT_WRITE,
		      MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (shared == MAP_FAILED || !nr_cpus || nr_cpus > 64) {
		puts("ADVOS_RESULT {\"ok\":false,\"error\":\"workload setup\"}");
		return;
	}
	for (unsigned index = 0; index < count; index++) {
		pid_t pid = fork();
		if (pid < 0)
			break;
		if (!pid)
			worker_run(&shared[index], index, duration, burst,
				   sleep_us, mode, nr_cpus, begin);
		children[started++] = pid;
	}
	uint64_t limit = begin + (duration + 2000) * 1000000ULL;
	bool done[MAX_WORKERS] = { false };
	while (ns(CLOCK_MONOTONIC) < limit && completed < started) {
		stayed_active = stayed_active && active();
		for (unsigned index = 0; index < started; index++) {
			int status;
			if (!done[index] &&
			    waitpid(children[index], &status, WNOHANG) ==
				    children[index]) {
				done[index] = true;
				completed++;
				if (!WIFEXITED(status) || WEXITSTATUS(status))
					errors++;
			}
		}
		usleep(5000);
	}
	for (unsigned index = 0; index < started; index++) {
		if (!done[index]) {
			kill(children[index], SIGKILL);
			waitpid(children[index], NULL, 0);
			errors++;
		}
		errors += shared[index].affinity_errors;
		progressed += shared[index].bursts > 0 &&
			      shared[index].cpu_ns > 0;
	}
	stayed_active = stayed_active && active();
	drain_log();
	printf("ADVOS_RESULT {\"ok\":true,\"active\":%s,\"workers\":%u,"
	       "\"completed\":%u,\"progressed\":%u,\"errors\":%u,\"warnings\":%u,\"cpu_ns\":[",
	       stayed_active ? "true" : "false", count, completed, progressed,
	       errors, warnings);
	for (unsigned i = 0; i < count; i++)
		printf("%s%llu", i ? "," : "",
		       (unsigned long long)shared[i].cpu_ns);
	printf("],\"bursts\":[");
	for (unsigned i = 0; i < count; i++)
		printf("%s%llu", i ? "," : "",
		       (unsigned long long)shared[i].bursts);
	printf("],\"max_gap_us\":[");
	for (unsigned i = 0; i < count; i++)
		printf("%s%llu", i ? "," : "",
		       (unsigned long long)(shared[i].max_gap_ns / 1000));
	puts("]}");
	munmap(shared, sizeof(*shared) * count);
}
int main(int argc, char **argv)
{
	char line[256];
	if (argc == 2)
		scheduler_path = argv[1];
	if (getpid() == 1) {
		mount("proc", "/proc", "proc", 0, NULL);
		mount("sysfs", "/sys", "sysfs", 0, NULL);
		mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
		mkdir("/tmp", 0700);
		mount("tmpfs", "/tmp", "tmpfs", 0, "size=16m");
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	kmsg = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
	drain_log();
	warnings =
		0; /* Only new diagnostics after this fixture starts count. */
	puts("ADVOS_READY");
	while (fgets(line, sizeof(line), stdin)) {
		unsigned count, duration, burst, sleep_us, mode;
		char extra;
		if (!strcmp(line, "environment\n")) {
			struct utsname info;
			if (uname(&info)) {
				puts("ADVOS_RESULT {\"ok\":false,\"error\":\"uname failed\"}");
				continue;
			}
			printf("ADVOS_RESULT {\"ok\":true,\"kernel_release\":");
			json_string(info.release);
			printf(",\"kernel_arch\":");
			json_string(info.machine);
			puts("}");
		} else if (!strcmp(line, "verify\n")) {
			pid_t pid = launch(true);
			int code = pid < 0 ? 125 : wait_bounded(pid, 20000);
			printf("ADVOS_RESULT {\"ok\":%s,\"exit_code\":%d}\n",
			       code ? "false" : "true", code);
		} else if (!strcmp(line, "start\n")) {
			stop_scheduler();
			unlink("/tmp/lab3-stats.json");
			scheduler_pid = launch(false);
			uint64_t limit = ns(CLOCK_MONOTONIC) + 5000000000ULL;
			while (scheduler_pid > 0 && !active() &&
			       ns(CLOCK_MONOTONIC) < limit)
				usleep(10000);
			printf("ADVOS_RESULT {\"ok\":%s,\"active\":%s}\n",
			       active() ? "true" : "false",
			       active() ? "true" : "false");
		} else if (!strcmp(line, "stop\n")) {
			int code = stop_scheduler();
			printf("ADVOS_RESULT {\"ok\":%s,\"active\":%s,\"exit_code\":%d}\n",
			       !active() && !code ? "true" : "false",
			       active() ? "true" : "false", code);
		} else if (!strcmp(line, "health\n")) {
			drain_log();
			printf("ADVOS_RESULT {\"ok\":true,\"active\":%s,\"warnings\":%u,\"log_available\":%s}\n",
			       active() ? "true" : "false", warnings,
			       kmsg >= 0 ? "true" : "false");
		} else if (!strcmp(line, "stats\n")) {
			char data[1024] = { 0 };
			for (unsigned retry = 0; retry < 20; retry++) {
				if (text_file("/tmp/lab3-stats.json", data,
					      sizeof(data)) &&
				    strchr(data, '}'))
					break;
				usleep(10000);
			}
			if (data[0] == '{' && strchr(data, '}'))
				printf("ADVOS_RESULT %s", data);
			else
				puts("ADVOS_RESULT {\"ok\":false,\"error\":\"stats unavailable\"}");
		} else if (!strcmp(line, "log\n")) {
			/* Diagnostic text is separate from the bounded JSON result. */
			char data[16384];
			int fd = open("/tmp/lab3-loader.log", O_RDONLY);
			if (fd >= 0) {
				off_t length = lseek(fd, 0, SEEK_END);
				lseek(fd,
				      length > (off_t)sizeof(data) - 1 ?
					      length - sizeof(data) + 1 :
					      0,
				      SEEK_SET);
				ssize_t count =
					read(fd, data, sizeof(data) - 1);
				if (count > 0) {
					data[count] = 0;
					puts(data);
				}
				close(fd);
			}
			puts("ADVOS_RESULT {\"ok\":true}");
		} else if (sscanf(line, "work %u %u %u %u %u %c", &count,
				  &duration, &burst, &sleep_us, &mode,
				  &extra) == 5 &&
			   count >= 1 && count <= MAX_WORKERS &&
			   duration >= 100 && duration <= 3000 && burst >= 1 &&
			   burst <= 100000 && sleep_us <= 100000 && mode <= 3) {
			workload(count, duration, burst, sleep_us, mode);
		} else if (!strcmp(line, "quit\n")) {
			break;
		} else {
			puts("ADVOS_RESULT {\"ok\":false,\"error\":\"invalid command\"}");
		}
	}
	stop_scheduler();
	if (getpid() == 1) {
		reboot(RB_POWER_OFF);
		for (;;)
			pause();
	}
	return 0;
}
