#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include "buckets.h"
#include "profiler.h"
#include "profiler.skel.h"

static volatile sig_atomic_t done;
static int verbosity = 1; /* 0: quiet, 1: normal, 2: verbose */
static FILE *log_stream;
static void stop(int sig) { (void)sig; done = 1; }

static void report(int level, const char *fmt, ...)
{
	va_list ap;

	if (level > verbosity)
		return;
	va_start(ap, fmt);
	vfprintf(log_stream ? log_stream : stderr, fmt, ap);
	va_end(ap);
	fflush(log_stream ? log_stream : stderr);
}

static int libbpf_report(enum libbpf_print_level level, const char *fmt, va_list ap)
{
	if (level == LIBBPF_DEBUG && verbosity < 2)
		return 0;
	if (level != LIBBPF_WARN && verbosity == 0)
		return 0;
	return vfprintf(log_stream ? log_stream : stderr, fmt, ap);
}

static __u64 clock_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

static void histogram(const __u64 *v, int size)
{
	putchar('[');
	for (int i = 0; i < size; i++)
		printf("%s%llu", i ? "," : "", v[i]);
	putchar(']');
}

static unsigned io_kind[512];

#include "profile.inc"
#include "symbols.inc"
#include "events.inc"

static bool precise_rss;

static void print_rss(__u32 pid)
{
	char path[64], line[256];
	unsigned long long kb;
	snprintf(path, sizeof(path), "/proc/%u/smaps_rollup", pid);
	FILE *fp = fopen(path, "r");
	if (fp) {
		while (fgets(line, sizeof(line), fp)) {
			if (sscanf(line, "Rss: %llu kB", &kb) == 1) {
				printf(",\"rss_bytes\":%llu", kb * 1024);
				fclose(fp);
				return;
			}
		}
		fclose(fp);
	}
	printf(",\"rss_bytes\":null");
}

static void print_resources(struct profiler_bpf *obj)
{
	int fd = bpf_map__fd(obj->maps.resources);
	struct resource_key k, next, *cursor = NULL;
	struct resource_counts v;
	const char *sep = "";

	printf(",\"resource_errors\":%llu,\"resources\":[", obj->bss->resource_errors);
	while (!bpf_map_get_next_key(fd, cursor, &next)) {
		k = next;
		cursor = &k;
		if (bpf_map_lookup_elem(fd, &k, &v))
			continue;
		const char *type = S_ISSOCK(k.type) ? "socket" : S_ISFIFO(k.type) ? "pipe" :
				   S_ISREG(k.type) ? "file" : "other";
		printf("%s{\"type\":\"%s\",\"dev\":%u,\"inode\":\"%llu\","
		       "\"reads\":%llu,\"read_bytes\":%llu,\"writes\":%llu,\"write_bytes\":%llu}",
		       sep, type, k.dev, k.ino, v.ops[0], v.bytes[0], v.ops[1], v.bytes[1]);
		sep = ",";
	}
	printf("]");
}

static void emit_user_stack(int map_fd, __u32 pid, __s32 stack_id)
{
	__u64 ips[MAX_STACK_DEPTH] = {};
	__u32 key = (__u32)stack_id;
	char frame[192];

	if (bpf_map_lookup_elem(map_fd, &key, ips))
		return;
	printf(",\"stack_id\":%d,\"stack\":[", stack_id);
	int printed = 0;
	for (int i = 0; i < MAX_STACK_DEPTH && ips[i]; i++) {
		if (printed++)
			putchar(',');
		format_ip(ips[i], (pid_t)pid, frame, sizeof(frame));
		json_escaped(frame);
	}
	putchar(']');
}

static __u64 print_threads(int fd, __u64 now)
{
	const char *states[] = {"unknown", "running", "runnable", "blocked", "exited"};
	__u32 key, *cursor = NULL;
	__u64 open = 0;
	struct thread t;
	int count = 0;

	printf("\"threads\":[");
	for (int i = 0; i < 4096 && !bpf_map_get_next_key(fd, cursor, &key); i++) {
		cursor = &key;
		if (bpf_map_lookup_elem(fd, &key, &t) || t.state > EXITED)
			continue;
		if (t.state == RUNNING && now > t.since) {
			open += now - t.since;
			t.run_ns += now - t.since;
		}
		printf("%s{\"tid\":%u,\"state\":\"%s\",\"cpu\":%d,\"run_ns\":%llu,"
		       "\"ready_ns\":%llu,\"blocked_ns\":%llu,\"switches\":%llu,"
		       "\"migrations\":%llu,\"errors\":%llu}", count++ ? "," : "",
		       t.tid, states[t.state], t.state == RUNNING ? (int)t.cpu : -1,
		       t.run_ns, t.ready_ns, t.blocked_ns, t.switches, t.migrations, t.errors);
	}
	printf("],");
	return open;
}

static int sample(struct profiler_bpf *obj, int n, struct totals *rows,
		  __u64 now, __u64 elapsed, const char *mode)
{
	static struct totals prev;
	struct totals sum = {}, d;
	__u32 zero = 0;

	if (bpf_map_lookup_elem(bpf_map__fd(obj->maps.counts), &zero, rows))
		return -1;
	for (int i = 0; i < n; i++) {
		sum.minor += rows[i].minor;
		sum.major += rows[i].major;
		sum.fault_samples += rows[i].fault_samples;
		if (rows[i].rss_ts > sum.rss_ts) {
			sum.rss_ts = rows[i].rss_ts;
			sum.rss_pages = rows[i].rss_pages;
		}
		sum.lost += rows[i].lost;
		sum.throttled += rows[i].throttled;
		sum.stack_failures += rows[i].stack_failures;
		sum.negative += rows[i].negative;
		sum.missing += rows[i].missing;
		sum.requests += rows[i].requests;
		sum.latency_ns += rows[i].latency_ns;
		sum.block_failed += rows[i].block_failed;
		sum.run += rows[i].run;
		sum.ready += rows[i].ready;
		sum.blocked += rows[i].blocked;
		sum.off += rows[i].off;
		sum.switches += rows[i].switches;
		sum.migrations += rows[i].migrations;
		sum.failures += rows[i].failures;
		for (int j = 0; j < 5; j++) {
			sum.ready_hist[j] += rows[i].ready_hist[j];
			sum.off_hist[j] += rows[i].off_hist[j];
		}
	}
	printf("{\"timestamp\":%lld,\"pid\":%u,\"mode\":\"%s\",\"end_ns\":%llu,\"elapsed_ns\":%llu,",
	       (long long)time(NULL), obj->rodata->target, mode, now, elapsed);
	sum.run += print_threads(bpf_map__fd(obj->maps.threads), now);
	if (sum.run < prev.run)
		sum.run = prev.run;
	d.run = sum.run - prev.run;
	for (int i = 0; i < 5; i++) {
		d.ready_hist[i] = sum.ready_hist[i] - prev.ready_hist[i];
		d.off_hist[i] = sum.off_hist[i] - prev.off_hist[i];
	}
	printf("\"cpu_time_ms\":%.3f,\"cpu_percent\":%.3f,\"context_switches\":%llu,"
	       "\"cpu_migrations\":%llu,\"runnable_delay_ms\":%.3f,\"off_cpu_time_ms\":%.3f,"
	       "\"blocked_ms\":%.3f,\"tracking_failures\":%llu,\"runnable_delay_histogram_us\":",
	       sum.run / 1e6, 100.0 * d.run / elapsed, sum.switches - prev.switches,
	       sum.migrations - prev.migrations, (sum.ready - prev.ready) / 1e6,
	       (sum.off - prev.off) / 1e6, (sum.blocked - prev.blocked) / 1e6,
	       sum.failures - prev.failures);
	histogram(d.ready_hist, 5);
	printf(",\"off_cpu_histogram_us\":");
	histogram(d.off_hist, 5);
	printf(",\"syscall_errors\":%llu,\"unmatched_exits\":%llu,\"stack_failures\":%llu",
	       sum.negative - prev.negative, sum.missing - prev.missing,
	       sum.stack_failures - prev.stack_failures);
	if (sum.fault_samples > prev.fault_samples)
		printf(",\"minor_faults\":%llu,\"major_faults\":%llu",
		       sum.minor - prev.minor, sum.major - prev.major);
	else
		printf(",\"minor_faults\":null,\"major_faults\":null");
	printf(",\"rss_estimate_bytes\":");
	if (sum.rss_ts > prev.rss_ts && sum.rss_pages)
		printf("%llu", sum.rss_pages * getpagesize());
	else
		printf("null");
	if (obj->progs.obs_block_done && bpf_program__autoload(obj->progs.obs_block_done))
		printf(",\"block_io\":{\"completed\":%llu,\"total_ns\":%llu,\"insert_errors\":%llu}",
		       sum.requests - prev.requests, sum.latency_ns - prev.latency_ns,
		       sum.block_failed - prev.block_failed);
	if (obj->rodata->follow_tree)
		printf(",\"tree\":{\"descendants\":%llu,\"insert_errors\":%llu}",
		       obj->bss->descendants, obj->bss->tree_errors);
	if (precise_rss)
		print_rss(obj->rodata->target);
	if (obj->rodata->resources_enabled)
		print_resources(obj);
	if (print_calls(bpf_map__fd(obj->maps.profiles), n, obj->rodata->sample_mask + 1))
		return -1;
	stack_printer = emit_user_stack;
	stack_map_fd = obj->rodata->capture_stacks ? bpf_map__fd(obj->maps.stacks) : -1;
	stack_target_pid = obj->rodata->target;
	print_events(sum.lost - prev.lost, sum.throttled - prev.throttled);
	/* Refill the transition budget only after this interval was drained. */
	if (obj->bss)
		__atomic_store_n(&obj->bss->produced, 0, __ATOMIC_RELAXED);
	prev = sum;
	puts("}");
	return fflush(stdout);
}

static long number(const char *arg, long max)
{
	char *end;
	errno = 0;
	long n = strtol(arg, &end, 10);
	return errno || end == arg || *end || n <= 0 || n > max ? -1 : n;
}

int main(int argc, char **argv)
{
	struct stat ns;
	long pid = argc > 1 ? number(argv[1], 0x7fffffff) : -1;
	int n = libbpf_num_possible_cpus(), result = 1;
	long us = 1000, ms = 1000, seconds = 0, keep = KEEP, every = 1;
	const char *out_path = NULL, *log_path = NULL;
	bool tree = false, resources = false, block = false;
	int stacks_opt = -1, i = 3;

	if (argc < 3 || pid < 1 || (strcmp(argv[2], "profile") &&
	    strcmp(argv[2], "trace") && strcmp(argv[2], "slow") &&
	    strcmp(argv[2], "economy")))
		goto usage;
	if (!strcmp(argv[2], "economy"))
		every = 16;
	if (argc > i && argv[i][0] != '-')
		us = number(argv[i++], 1000000000);
	for (; i < argc; i++) {
		if (!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quiet"))
			verbosity = 0;
		else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose"))
			verbosity = 2;
		else if ((!strcmp(argv[i], "-i") || !strcmp(argv[i], "--interval-ms")) && i+1 < argc)
			ms = number(argv[++i], 60000);
		else if ((!strcmp(argv[i], "-d") || !strcmp(argv[i], "--seconds") ||
			  !strcmp(argv[i], "--duration")) && i+1 < argc)
			seconds = number(argv[++i], 86400);
		else if ((!strcmp(argv[i], "-o") || !strcmp(argv[i], "--output")) && i+1 < argc)
			out_path = argv[++i];
		else if (!strcmp(argv[i], "--log-file") && i+1 < argc)
			log_path = argv[++i];
		else if (!strcmp(argv[i], "--keep") && i+1 < argc)
			keep = number(argv[++i], KEEP_MAX);
		else if (!strcmp(argv[i], "--sample-every") && i+1 < argc)
			every = number(argv[++i], 1024);
		else if (!strcmp(argv[i], "--tree"))
			tree = true;
		else if (!strcmp(argv[i], "--rss"))
			precise_rss = true;
		else if (!strcmp(argv[i], "--resources"))
			resources = true;
		else if (!strcmp(argv[i], "--block-io"))
			block = true;
		else if (!strcmp(argv[i], "--stacks"))
			stacks_opt = 1;
		else if (!strcmp(argv[i], "--no-stacks"))
			stacks_opt = 0;
		else
			goto usage;
	}
	if (tree && strcmp(argv[2], "profile"))
		goto usage;
	if (resources && !strcmp(argv[2], "economy"))
		goto usage;
	if (us < 1 || ms < 50 || seconds < 0 || keep < 1 || every < 1 || (every & (every - 1)) ||
	    (out_path && !*out_path) || (log_path && !*log_path))
		goto usage;
	if (log_path) {
		log_stream = fopen(log_path, "a");
		if (!log_stream) {
			perror("open log file");
			return 1;
		}
	}
	if (out_path && !freopen(out_path, "w", stdout)) {
		perror("open output file");
		if (log_stream)
			fclose(log_stream);
		return 1;
	}
	libbpf_set_print(libbpf_report);
	struct pollfd target = {.fd = syscall(SYS_pidfd_open, pid, 0), .events = POLLIN};
	if (target.fd < 0 || stat("/proc/self/ns/pid", &ns) || n <= 0) {
		report(0, "pidfd or PID namespace: %s\n", strerror(errno));
		if (log_stream)
			fclose(log_stream);
		return 1;
	}
	struct ring_buffer *ring = NULL;
	struct totals *rows = calloc(n, sizeof(*rows));
	struct profiler_bpf *obj = profiler_bpf__open();
	cpu_profiles = calloc(n, sizeof(*cpu_profiles));
	if (!obj || !rows || !cpu_profiles)
		goto out;
	obj->rodata->tracing = strcmp(argv[2], "profile") != 0 && strcmp(argv[2], "economy") != 0;
	obj->rodata->economy = !strcmp(argv[2], "economy");
	obj->rodata->slow_only = !strcmp(argv[2], "slow");
	obj->rodata->capture_stacks = stacks_opt >= 0 ? (bool)stacks_opt : obj->rodata->tracing;
	obj->rodata->threshold = us * 1000ULL;
	obj->rodata->keep = keep;
	obj->rodata->sample_mask = every - 1;
	batch.limit = keep;
	if (obj->rodata->economy) {
		bpf_program__set_autoload(obj->progs.wake, false);
		bpf_program__set_autoload(obj->progs.first_wake, false);
		bpf_program__set_autoload(obj->progs.move_cpu, false);
	}
	const int reads[] = {SYS_read, SYS_readv, SYS_pread64, SYS_recvfrom, SYS_recvmsg};
	const int writes[] = {SYS_write, SYS_writev, SYS_pwrite64, SYS_sendto, SYS_sendmsg};
	for (unsigned i = 0; i < sizeof(reads)/sizeof(*reads); i++)
		if ((unsigned)reads[i] < sizeof(obj->rodata->io_kind))
			io_kind[reads[i]] = 1;
	for (unsigned i = 0; i < sizeof(writes)/sizeof(*writes); i++)
		if ((unsigned)writes[i] < sizeof(obj->rodata->io_kind))
			io_kind[writes[i]] = 2;
	for (unsigned i = 0; i < sizeof(obj->rodata->io_kind); i++)
		obj->rodata->io_kind[i] = io_kind[i];
	obj->rodata->target = pid;
	obj->rodata->ns_inode = ns.st_ino;
	obj->rodata->follow_tree = tree;
	obj->rodata->resources_enabled = resources;
	if (!block) {
		bpf_program__set_autoload(obj->progs.obs_block_issue, false);
		bpf_program__set_autoload(obj->progs.obs_block_done, false);
	}
	if (profiler_bpf__load(obj) || profiler_bpf__attach(obj))
		goto out;

	if (obj->rodata->tracing) {
		ring = ring_buffer__new(bpf_map__fd(obj->maps.events), receive, &batch, NULL);
		if (!ring)
			goto out;
	}
	signal(SIGINT, stop);
	signal(SIGTERM, stop);
	if (obj->rodata->capture_stacks)
		refresh_vmas((pid_t)pid);
	report(1, "Watching PID %ld\n", pid);
	report(2, "Profiler mode=%s threshold_us=%ld interval_ms=%ld seconds=%ld keep=%ld sample_every=%ld\n",
	       argv[2], us, ms, seconds, keep, every);
	__u64 last = clock_ns(), interval_ns = ms * 1000000ULL;
	__u64 deadline = seconds ? last + seconds * 1000000000ULL : ~0ULL;
	for (;;) {
		__u64 due = last + interval_ns, before = clock_ns();
		if (due > deadline)
			due = deadline;
		int wait = due <= before ? 0 : (due - before + 999999) / 1000000;
		int exited = done ? 0 : poll(&target, 1, ring && wait > 50 ? 50 : wait);
		if (exited < 0 && errno == EINTR)
			continue;
		if (ring && ring_buffer__consume(ring) < 0)
			goto out;
		if (obj->rodata->capture_stacks && batch.retained && !exited)
			refresh_vmas((pid_t)pid);
		__u64 now = clock_ns();
		if (!done && !exited && now < due)
			continue;
		if (exited < 0 || sample(obj, n, rows, now, now - last, argv[2]))
			goto out;
		if (done || exited || now >= deadline)
			break;
		last = now;
	}
	result = 0;
out:
	ring_buffer__free(ring);
	profiler_bpf__destroy(obj);
	free_vmas();
	free(cpu_profiles);
	free(rows);
	close(target.fd);
	if (log_stream)
		fclose(log_stream);
	return result;
usage:
	fprintf(stderr, "Usage: %s PID profile|economy|slow|trace [threshold_us] "
	        "[-i|--interval-ms 50..60000] [-d|--seconds 1..86400] "
	        "[-o|--output FILE] [--log-file FILE] [--keep 1..%d] "
	        "[--sample-every 1|2|4|...|1024] [--tree] [--rss] [--resources] [--block-io] [--stacks|--no-stacks] "
	        "[-q|--quiet] [-v|--verbose]\n",
	        argv[0], KEEP_MAX);
	return 1;
}
