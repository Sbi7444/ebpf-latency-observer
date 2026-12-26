/* Privilege-free replay source for eBPF Latency Observer. Measures only explicit calls below. */
#include <errno.h>
#include <linux/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "../observer/buckets.h"
#include "../observer/profiler.h"
#include "../observer/events.inc"

static __u64 now(clockid_t clock)
{
	struct timespec ts;
	if (clock_gettime(clock, &ts))
		abort();
	return ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

static void histogram(const __u64 *v, int n)
{
	putchar('[');
	for (int i = 0; i < n; i++)
		printf("%s%llu", i ? "," : "", v[i]);
	putchar(']');
}

static const unsigned ids[] = {SYS_gettid, SYS_close, SYS_clock_nanosleep};
static const char *names[] = {"gettid", "close", "clock_nanosleep"};
static struct profile calls[3];
static __u64 peak[3];

static void measure(int index, long delay)
{
	struct timespec ts = {.tv_nsec = delay};
	long ret;
	__u64 start = now(CLOCK_MONOTONIC);

	if (index == 2)
		ret = syscall(SYS_clock_nanosleep, CLOCK_MONOTONIC, 0, &ts, NULL);
	else if (index == 1)
		ret = syscall(SYS_close, -1);
	else
		ret = syscall(SYS_gettid);
	int error = errno;
	__u64 end = now(CLOCK_MONOTONIC), ns = end - start;

	record_call(&calls[index], ns, ret, 1000000);
	if (ns >= 1000000) {
		struct profiler_event e = {
			.version = 1, .kind = SLOW, .ts = end, .tid = getpid(),
			.cpu = -1, .id = ids[index], .ret = ret < 0 ? -error : ret,
			.duration_ns = ns, .unknown_ns = ns,
		};
		receive(&batch, &e, sizeof(e));
	}
}

int main(int argc, char **argv)
{
	int seconds = argc == 2 ? atoi(argv[1]) : 10;

	if (seconds < 1 || seconds > 300)
		return 1;
	for (int i = 0; i < seconds; i++) {
		struct profile all = {};
		__u64 start = now(CLOCK_MONOTONIC), cpu = now(CLOCK_PROCESS_CPUTIME_ID);
		__u64 end;

		do {
			for (int j = 0; j < 256; j++)
				measure(0, 0);
			measure(1, 0);
			measure(2, (2 + (i * 7) % 12) * 1000000);
			end = now(CLOCK_MONOTONIC);
		} while (end - start < 1000000000);
		cpu = now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
		printf("{\"mode\":\"userspace timing only\",\"timestamp\":%lld,\"pid\":%d,"
		       "\"elapsed_ns\":%llu,\"end_ns\":%llu,\"cpu_percent\":%.3f,\"calls\":[",
		       (long long)time(NULL), getpid(), end - start, end, cpu * 100.0 / (end - start));
		for (int j = 0; j < 3; j++) {
			struct profile *p = &calls[j];

			combine(&all, p);
			if (p->max_ns > peak[j])
				peak[j] = p->max_ns;
			printf("%s{\"id\":%u,\"name\":\"%s\",\"count\":%llu,\"total_ns\":%llu,"
			       "\"errors\":%llu,\"max_ns\":%llu,\"hist\":", j ? "," : "",
			       ids[j], names[j], p->count, p->total_ns, p->errors, peak[j]);
			histogram(p->hist, 32);
			putchar('}');
			*p = (struct profile){};
		}
		printf("],\"syscall_count\":%llu,\"syscall_errors\":%llu,\"slow_count\":%llu,"
		       "\"syscall_duration_histogram\":", all.count, all.errors, all.slow);
		histogram(all.coarse, 5);
		print_events(0, 0);
		puts("}");
		fflush(stdout);
	}
}
