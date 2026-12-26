/* Paced UNIX socket example using the workload’s symbol/price file. */
#include <errno.h>
#include <linux/types.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../market-data/unix-sock/include/utils.h"
#include "../observer/buckets.h"
#include "../observer/profiler.h"
#include "../observer/events.inc"

#define ROWS 10000
#define GROUP 100
static PacketData feed[ROWS];
static __u64 delivery[GROUP];

static __u64 nanos(struct timespec t)
{
	return t.tv_sec * 1000000000ULL + t.tv_nsec;
}

static __u64 now(clockid_t clock)
{
	struct timespec t;
	if (clock_gettime(clock, &t))
		abort();
	return nanos(t);
}

static int produce(int fd, int delay, int passes)
{
	struct timespec pause = {.tv_nsec = delay * 1000L};

	for (int pass = 0; !passes || pass < passes; pass++) {
		for (int i = 0; i < ROWS; i++) {
			if (delay && nanosleep(&pause, NULL))
				return 1;
			if (clock_gettime(CLOCK_MONOTONIC, &feed[i].timestamp) ||
			    send(fd, &feed[i], sizeof(PacketData), 0) != sizeof(PacketData))
				return 1;
		}
	}
	return 0;
}

static int compare(const void *x, const void *y)
{
	__u64 a = *(const __u64 *)x, b = *(const __u64 *)y;
	return (a > b) - (a < b);
}

static void histogram(const __u64 *v, int n)
{
	for (int i = 0; i < n; i++)
		printf("%s%llu", i ? "," : "[", v[i]);
	putchar(']');
}

static int consume(int fd, int passes)
{
	__u64 peak = 0;
	PacketData packet;

	for (int pass = 1; !passes || pass <= passes; pass++) {
		for (int base = 0; base < ROWS; base += GROUP) {
			struct profile p = {};
			__u64 start = now(CLOCK_MONOTONIC), cpu = now(CLOCK_PROCESS_CPUTIME_ID);
			__u64 end = start;

			for (int j = 0; j < GROUP; j++) {
				__u64 begin = now(CLOCK_MONOTONIC);
				long ret = syscall(SYS_recvfrom, fd, &packet, sizeof(packet), 0, NULL, NULL);
				end = now(CLOCK_MONOTONIC);
				if (ret != sizeof(packet) || strcmp(packet.symbol, feed[base+j].symbol)
				    || packet.price != feed[base+j].price)
					return 1;
				delivery[j] = end - nanos(packet.timestamp);
				__u64 ns = end - begin;
				record_call(&p, ns, ret, 15000000);
				if (ns >= 15000000) {
					struct profiler_event e = {
						.version = 1, .kind = SLOW, .ts = end, .tid = getpid(),
						.cpu = -1, .id = SYS_recvfrom, .ret = ret,
						.duration_ns = ns, .unknown_ns = ns,
					};
					receive(&batch, &e, sizeof(e));
				}
			}
			cpu = now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
			qsort(delivery, GROUP, sizeof(*delivery), compare);
			if (p.max_ns > peak)
				peak = p.max_ns;
			printf("{\"mode\":\"UNIX feed / user timing\",\"timestamp\":%lld,\"pid\":%d,"
			       "\"elapsed_ns\":%llu,\"end_ns\":%llu,\"cpu_percent\":%.3f,"
			       "\"feed\":{\"row\":%d,\"rows\":%d,\"pass\":%d,\"symbol\":\"%s\","
			       "\"price\":%u,\"p99_ns\":%llu,\"median_ns\":%llu},"
			       "\"syscall_count\":%llu,\"syscall_errors\":0,\"slow_count\":%llu,"
			       "\"syscall_duration_histogram\":",
			       (long long)time(NULL), getpid(), end-start, end, cpu*100.0/(end-start),
			       base+GROUP, ROWS, pass, packet.symbol, packet.price, delivery[98],
			       delivery[49], p.count, p.slow);
			histogram(p.coarse, 5);
			printf(",\"calls\":[{\"id\":%d,\"name\":\"recvfrom\",\"count\":%llu,"
			       "\"total_ns\":%llu,\"max_ns\":%llu,\"errors\":0,\"hist\":",
			       SYS_recvfrom, p.count, p.total_ns, peak);
			histogram(p.hist, 32);
			printf("}]");
			print_events(0, 0);
			puts("}");
			if (fflush(stdout))
				return 1;
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	int fd[2], status;
	int delay = argc > 1 ? atoi(argv[1]) : 10000;
	int passes = argc > 2 ? atoi(argv[2]) : 1;
	if (delay < 0 || delay > 100000 || passes < 0)
		return 1;
	for (int i = 0; i < ROWS; i++)
		if (scanf("%6[A-Z] %u ", feed[i].symbol, &feed[i].price) != 2)
			return 1;
	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fd))
		return 1;
	pid_t child = fork();
	if (child < 0)
		return 1;
	if (!child) {
		close(fd[0]);
		_exit(produce(fd[1], delay, passes));
	}
	close(fd[1]);
	int rc = consume(fd[0], passes);
	close(fd[0]);
	return rc || waitpid(child, &status, 0) != child || status != 0;
}
