#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
#include <linux/types.h>
#include <bpf/libbpf.h>

#include "observer.h"
#include "observer.skel.h"

#define SAMPLE_INTERVAL_MS 1000

static volatile sig_atomic_t stopping;
static int log_level = 1; /* 0: quiet, 1: normal, 2: verbose */
static FILE *diag_out;

static void on_signal(int sign)
{
	(void)sign;
	stopping = 1;
}

static void diag(int level, const char *fmt, ...)
{
	va_list ap;

	if (level > log_level)
		return;
	va_start(ap, fmt);
	vfprintf(diag_out ? diag_out : stderr, fmt, ap);
	va_end(ap);
	fflush(diag_out ? diag_out : stderr);
}

static int libbpf_diag(enum libbpf_print_level level, const char *fmt, va_list ap)
{
	if (level == LIBBPF_DEBUG && log_level < 2)
		return 0;
	if (level != LIBBPF_WARN && log_level == 0)
		return 0;
	return vfprintf(diag_out ? diag_out : stderr, fmt, ap);
}

static long parse_range(const char *str, long min, long max)
{
	char *end;
	long val;

	errno = 0;
	val = strtol(str, &end, 10);
	if (errno || end == str || *end || val < min || val > max)
		return -1;
	return val;
}

static int parse_pid(const char *str, pid_t *pid)
{
	char *end;
	long val;

	errno = 0;
	val = strtol(str, &end, 10);
	if (errno || end == str || *end || val <= 0 || val > INT_MAX)
		return -1;

	*pid = (pid_t)val;
	return 0;
}

static void stats_add(struct syscall_stats *dst,
			  const struct syscall_stats *src)
{
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] += src->duration_hist[b];

	dst->errors += src->errors;
	dst->unmatched_exits += src->unmatched_exits;
	dst->start_failures += src->start_failures;
}

static void stats_sub(struct syscall_stats *dst,
			  const struct syscall_stats *src)
{
	/* (DONE) TODO 5: dst -= src, field by field (see stats_add()). */
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] -= src->duration_hist[b];

	dst->errors -= src->errors;
	dst->unmatched_exits -= src->unmatched_exits;
	dst->start_failures -= src->start_failures;
}

static int read_totals(const struct bpf_map *map, struct syscall_stats *percpu,
			   int ncpus, struct syscall_stats *total)
{
	__u32 zero = 0;
	int cpu;
	int err;

	/*
	 * (DONE) TODO 6: stats is a PERCPU_ARRAY. Read key 0 into percpu (one entry
	 * per CPU) with bpf_map__lookup_elem() and sum all entries into total.
	 */
	err = bpf_map__lookup_elem(map, &zero, sizeof(zero), percpu,
				   (size_t)ncpus * sizeof(*percpu), 0);
	if (err)
		return err;

	memset(total, 0, sizeof(*total));
	for (cpu = 0; cpu < ncpus; cpu++)
		stats_add(total, &percpu[cpu]);

	return 0;
}

static void print_sample(pid_t pid, const struct syscall_stats *s)
{
	unsigned long long calls = 0;
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		calls += s->duration_hist[b];

	printf("{\"timestamp\":%lld,\"pid\":%d", (long long)time(NULL), pid);
	printf(",\"syscall_count\":%llu", calls);
	printf(",\"syscall_errors\":%llu", (unsigned long long)s->errors);
	printf(",\"unmatched_exits\":%llu",
		   (unsigned long long)s->unmatched_exits);
	printf(",\"start_failures\":%llu",
		   (unsigned long long)s->start_failures);
	printf(",\"syscall_duration_histogram\":[");
	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		printf("%s%llu", b ? "," : "",
			   (unsigned long long)s->duration_hist[b]);
	printf("]}\n");
	fflush(stdout);
}

static __u64 mono_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (__u64)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

int main(int argc, char **argv)
{
	struct syscall_stats prev = {0}, cur, delta;
	struct syscall_stats *percpu = NULL;
	struct observer_bpf *skel = NULL;
	const char *out_path = NULL, *log_path = NULL;
	FILE *out_file = NULL;
	long interval_ms = SAMPLE_INTERVAL_MS, duration_sec = 0;
	int ret = 1, i;
	int ncpus;
	pid_t pid;
	int err;

	if (argc < 2 || parse_pid(argv[1], &pid))
		goto usage;
	for (i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quiet"))
			log_level = 0;
		else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose"))
			log_level = 2;
		else if ((!strcmp(argv[i], "-i") || !strcmp(argv[i], "--interval-ms")) && i + 1 < argc)
			interval_ms = parse_range(argv[++i], 50, 60000);
		else if ((!strcmp(argv[i], "-d") || !strcmp(argv[i], "--seconds") ||
			  !strcmp(argv[i], "--duration")) && i + 1 < argc)
			duration_sec = parse_range(argv[++i], 1, 86400);
		else if ((!strcmp(argv[i], "-o") || !strcmp(argv[i], "--output")) && i + 1 < argc)
			out_path = argv[++i];
		else if (!strcmp(argv[i], "--log-file") && i + 1 < argc)
			log_path = argv[++i];
		else
			goto usage;
	}
	if (interval_ms < 50 || duration_sec < 0 ||
	    (out_path && !*out_path) || (log_path && !*log_path))
		goto usage;

	if (log_path) {
		diag_out = fopen(log_path, "a");
		if (!diag_out) {
			perror("open log file");
			return 1;
		}
	}
	if (out_path) {
		out_file = freopen(out_path, "w", stdout);
		if (!out_file) {
			perror("open output file");
			if (diag_out)
				fclose(diag_out);
			return 1;
		}
	}
	libbpf_set_print(libbpf_diag);

	ncpus = libbpf_num_possible_cpus();
	if (ncpus <= 0) {
		diag(0, "Cannot determine CPU count: %s\n", strerror(-ncpus));
		goto out;
	}

	percpu = calloc(ncpus, sizeof(*percpu));
	if (!percpu) {
		diag(0, "calloc failed: %s\n", strerror(errno));
		goto out;
	}

	skel = observer_bpf__open();
	if (!skel) {
		diag(0, "Failed to open BPF object\n");
		goto out;
	}
	struct stat ns;

	/* Namespace identity only. All performance counters come from BPF. */
	if (stat("/proc/self/ns/pid", &ns)) {
		diag(0, "stat PID namespace: %s\n", strerror(errno));
		goto out;
	}
	skel->rodata->ns_dev = ns.st_dev;
	skel->rodata->ns_ino = ns.st_ino;
	skel->rodata->target_tgid = pid;

	err = observer_bpf__load(skel);
	if (!err)
		err = observer_bpf__attach(skel);
	if (err) {
		diag(0, "Failed to load/attach BPF programs: %s\n",
		     strerror(-err));
		goto out;
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	diag(1, "Watching PID %d; Ctrl-C to stop.\n", pid);
	diag(2, "Configured interval=%ldms duration=%lds cpus=%d ns_ino=%llu\n",
	     interval_ms, duration_sec, ncpus, (unsigned long long)ns.st_ino);

	__u64 start_ns = mono_ns();
	__u64 next_ns = start_ns + (__u64)interval_ms * 1000000ULL;
	__u64 end_ns = duration_sec ? start_ns + (__u64)duration_sec * 1000000000ULL : ~0ULL;

	while (!stopping) {
		__u64 now = mono_ns();
		__u64 target_ns = next_ns < end_ns ? next_ns : end_ns;

		if (now < target_ns) {
			struct timespec req = {
				.tv_sec = (time_t)((target_ns - now) / 1000000000ULL),
				.tv_nsec = (long)((target_ns - now) % 1000000000ULL),
			};
			nanosleep(&req, NULL);
		}
		if (stopping)
			break; /* don't emit a partial interval */

		err = read_totals(skel->maps.stats, percpu, ncpus, &cur);
		if (err) {
			diag(0, "Failed to read stats: %s\n", strerror(-err));
			goto out;
		}
		delta = cur;
		stats_sub(&delta, &prev);
		prev = cur;
		print_sample(pid, &delta);
		diag(2, "Sampled PID %d: errors=%llu unmatched=%llu start_failures=%llu\n",
		     pid, (unsigned long long)delta.errors,
		     (unsigned long long)delta.unmatched_exits,
		     (unsigned long long)delta.start_failures);
		now = mono_ns();
		if (now >= end_ns)
			break;
		next_ns += (__u64)interval_ms * 1000000ULL;
		if (next_ns <= now)
			next_ns = now + (__u64)interval_ms * 1000000ULL;
	}
	ret = 0;

out:
	observer_bpf__destroy(skel);
	free(percpu);
	if (diag_out)
		fclose(diag_out);
	return ret;
usage:
	fprintf(stderr, "Usage: %s PID [-i|--interval-ms 50..60000] "
		"[-d|--seconds 1..86400] [-o|--output FILE] "
		"[--log-file FILE] [-q|--quiet] [-v|--verbose]\n", argv[0]);
	return 1;
}
