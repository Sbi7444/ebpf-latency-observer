/* Host-side sequence test. No kernel load or verifier is involved. */
#define BPF_NO_PRESERVE_ACCESS_INDEX
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>
#undef bpf_core_read
#define bpf_core_read(dst, len, src) (__builtin_memcpy(dst, src, len), 0)
const volatile __u32 target = 42, ns_inode = 33;
const volatile bool tracing = 1, capture_stacks = 1;
const volatile __u64 threshold = 10;
const volatile __u32 keep = 100;
#include "../observer/profiler.bpf.c"

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
static struct task_struct other, leader, subject;
static struct pid_namespace space;
static struct {
	struct pid pid;
	struct upid ids[2];
} leader_id, worker_id;
static struct thread tracked;
static struct totals counters;
static struct profile calls;
static struct profiler_event last_event;
static __u64 instant;
static __u32 processor;
static bool full;

static void *get(void *map, const void *key)
{
	if (map == &counts)
		return &counters;
	if (map == &profiles)
		return &calls;
	if (map == &threads && tracked.tid && *(__u32 *)key == subject.pid)
		return &tracked;
	return NULL;
}

static long put(void *map, const void *key, const void *value, __u64 flags)
{
	if (map != &threads)
		return -1;
	tracked = *(struct thread *)value;
	return 0;
}

static void *reserve(void *ring, __u64 size, __u64 flags)
{
	return full ? NULL : &last_event;
}

static long stackid(void *ctx, void *map, __u64 flags)
{
	(void)ctx;
	return map == &stacks && (flags & BPF_F_USER_STACK) ? 7 : -1;
}
static void submit(void *data, __u64 flags) {}
static __u64 stamp(void) { return instant; }
static __u64 identity(void) { return ((__u64)subject.tgid << 32) | subject.pid; }
static __u32 core(void) { return processor; }
static struct task_struct *current_task(void) { return &subject; }

int main(void)
{
	bpf_map_update_elem = put;
	bpf_map_lookup_elem = get;
	bpf_get_current_task_btf = current_task;
	bpf_get_current_pid_tgid = identity;
	bpf_get_smp_processor_id = core;
	bpf_ktime_get_ns = stamp;
	bpf_ringbuf_reserve = reserve;
	bpf_ringbuf_submit = submit;
	bpf_get_stackid = stackid;
	space.ns.inum = 32;
	leader.thread_pid = &leader_id.pid;
	leader_id.pid.level = 1;
	leader_id.pid.numbers[1] = (struct upid){.nr = 42, .ns = &space};
	subject.thread_pid = &worker_id.pid;
	worker_id.pid.level = 1;
	worker_id.pid.numbers[1] = (struct upid){.nr = 43, .ns = &space};
	subject.pid = 901;
	subject.tgid = 900;
	subject.group_leader = &leader;
	subject.start_boottime = 5;
	other.tgid = 42;
	other.group_leader = &other;
	CHECK(!matches(&subject));
	space.ns.inum = 33;
	instant = 10;
	____created(NULL, &other, &subject);
	CHECK(last_event.kind == STARTED && tracked.tid == 43 && host_tgid == 900);
	____first_wake(NULL, &subject);
	instant = 12;
	____sw(NULL, 0, &other, &subject, 1);
	CHECK(tracked.state == RUNNING && tracked.ready_ns == 2);
	instant = 15;
	____enter_call(NULL, NULL, 7);
	instant = 17;
	____sw(NULL, 0, &subject, &other, 1);
	instant = 25;
	____wake(NULL, &other);
	CHECK(tracked.state == BLOCKED);
	____wake(NULL, &subject);
	CHECK(last_event.kind == WAKE);
	____move_cpu(NULL, &subject, 3);
	processor = 3;
	instant = 28;
	____sw(NULL, 0, &other, &subject, 0);
	instant = 31;
	____exit_call((void *)1, NULL, -9);
	CHECK(last_event.kind == SLOW && last_event.duration_ns == 16 && last_event.stack_id == 7);
	CHECK(last_event.run_ns == 5 && last_event.blocked_ns == 8);
	CHECK(last_event.ready_ns == 3 && !last_event.unknown_ns);
	CHECK(calls.count == 1 && calls.errors == 1 && calls.slow == 1);
	CHECK(tracked.migrations == 1 && tracked.cpu == 3 && counters.off == 11);
	full = 1;
	____sw(NULL, 1, &subject, &other, 1);
	CHECK(counters.lost == 1 && tracked.state == READY);
	full = 0;
	____sw(NULL, 0, &other, &subject, 1);
	____terminated(NULL, &subject);
	CHECK(last_event.kind == EXITED);
	subject.start_boottime++;
	____created(NULL, &other, &subject);
	CHECK(!tracked.errors && !tracked.switches && !tracked.start);
	/* An exhausted transition budget withholds the record, not the accounting. */
	produced = keep;
	__u64 switches = counters.switches;
	last_event.kind = 0;
	____sw(NULL, 1, &subject, &other, 1);
	CHECK(counters.throttled == 1 && counters.switches == switches + 1 && !last_event.kind);
	CHECK(tracked.state == READY && produced == keep);
	return 0;
}
