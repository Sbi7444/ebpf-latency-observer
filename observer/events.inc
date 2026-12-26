#include "transport.h"

static struct batch batch;
static void (*stack_printer)(int, __u32, __s32);
static int stack_map_fd = -1;
static __u32 stack_target_pid;

static void print_events(__u64 lost, __u64 throttled)
{
	const char *names[] = {"unknown", "running", "runnable", "blocked", "thread_exit",
			       "thread_start", "wakeup", "migrate", "slow"};

	/*
	 * dropped counts records that were produced but never reached user space
	 * intact. throttled and skipped transitions were withheld on purpose by
	 * the per-interval budget. Aggregate counters include all of them.
	 */
	printf(",\"dropped\":%llu,\"ring_lost\":%llu,\"invalid\":%llu,\"throttled\":%llu,"
	       "\"skipped\":%llu,\"transitions_retained\":%u,\"slow_received\":%llu,"
	       "\"slow_retained\":%u,\"complete_until_ns\":",
	       lost + batch.malformed, lost, batch.malformed, throttled, batch.skipped,
	       batch.count, batch.slow_seen, batch.retained);
	if ((throttled || batch.skipped) && batch.count)
		printf("%llu", batch.changes[batch.count - 1].ts);
	else
		printf("null");
	printf(",\"events\":[");
	for (unsigned i = 0; i < batch.count + batch.retained; i++) {
		struct profiler_event *e = i < batch.count ? &batch.changes[i] : &batch.slow[i - batch.count];

		printf("%s{\"ts\":%llu,\"tid\":%u,\"cpu\":%d,\"type\":\"%s\"",
		       i ? "," : "", e->ts, e->tid, e->cpu, names[e->kind]);
		if (e->kind == SLOW)
			printf(",\"id\":%u,\"ret\":%lld,\"duration_ns\":%llu,\"run_ns\":%llu,"
			       "\"ready_ns\":%llu,\"blocked_ns\":%llu,\"unknown_ns\":%llu",
			       e->id, e->ret, e->duration_ns, e->run_ns, e->ready_ns,
			       e->blocked_ns, e->unknown_ns);
		if (e->kind == SLOW && e->fd >= 0)
			printf(",\"fd\":%d", e->fd);
		if (e->kind == SLOW && e->stack_id >= 0 && stack_printer && stack_map_fd >= 0)
			stack_printer(stack_map_fd, stack_target_pid, e->stack_id);
		putchar('}');
	}
	putchar(']');
	batch.count = batch.retained = batch.skipped = batch.malformed = batch.slow_seen = 0;
}
