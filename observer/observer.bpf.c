#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include "observer.h"

/* TODO 1: Map ns to a bucket: <10us, <100us, <1ms, <10ms, >=10ms. */
/* duration_bucket() is shared with Profiler and the boundary tests. */
#include "buckets.h"

char LICENSE[] SEC("license") = "Dual BSD/GPL";

const volatile __u32 target_tgid;

const volatile __u64 ns_dev;
const volatile __u64 ns_ino;
__u32 host_tgid;
__u64 host_born;

/* Syscall entry time per thread */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u64);   /* pid_tgid */
	__type(value, __u64); /* entry time, ns */
} syscall_start SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct syscall_stats);
} stats SEC(".maps");

static __always_inline __u64 target_key(__u64 **slot_out)
{
	__u64 id = bpf_get_current_pid_tgid();
	__u32 tgid = id >> 32;

	if (!tgid)
		return 0;
	if (host_tgid) {
		if (tgid != host_tgid)
			return 0;
		__u64 *slot = bpf_map_lookup_elem(&syscall_start, &id);
		if (slot) {
			*slot_out = slot;
			return id;
		}
		struct task_struct *task = (struct task_struct *)bpf_get_current_task();
		struct task_struct *leader = NULL;
		__u64 born = 0;

		if (task && !bpf_probe_read_kernel(&leader, sizeof(leader), &task->group_leader) &&
		    leader && !bpf_probe_read_kernel(&born, sizeof(born), &leader->start_boottime) &&
		    born == host_born)
			return id;
	}

	struct bpf_pidns_info ns = {};

	if (bpf_get_ns_current_pid_tgid(ns_dev, ns_ino, &ns, sizeof(ns)) || ns.tgid != target_tgid)
		return 0;

	struct task_struct *task = (struct task_struct *)bpf_get_current_task();
	struct task_struct *leader = NULL;
	__u64 born = 0;

	if (task && !bpf_probe_read_kernel(&leader, sizeof(leader), &task->group_leader) &&
	    leader && !bpf_probe_read_kernel(&born, sizeof(born), &leader->start_boottime) && born) {
		host_born = born;
		host_tgid = tgid;
	}
	return id;
}

static __always_inline struct syscall_stats *this_cpu_stats(void)
{
	__u32 zero = 0;

	return bpf_map_lookup_elem(&stats, &zero);
}

SEC("tracepoint/raw_syscalls/sys_enter")
int on_sys_enter(void *ctx)
{
	/*
	 * TODO 2: If the current thread belongs to target_tgid, store the
	 * entry timestamp (bpf_ktime_get_ns()) in syscall_start, keyed by
	 * pid_tgid. Increment start_failures if the update fails.
	 */
	__u64 *slot = NULL, key = target_key(&slot), now;

	if (!key)
		return 0;

	now = bpf_ktime_get_ns();
	if (slot) {
		*slot = now;
		return 0;
	}
	if (bpf_map_update_elem(&syscall_start, &key, &now, BPF_ANY)) {
		struct syscall_stats *s = this_cpu_stats();

		if (s)
			s->start_failures++;
	}
	return 0;
}

SEC("tracepoint/raw_syscalls/sys_exit")
int on_sys_exit(struct trace_event_raw_sys_exit *ctx)
{
	/*
	 * TODO 3: For target threads:
	 *  - look up the entry timestamp; if missing, increment unmatched_exits
	 *  - compute the duration, delete the entry from syscall_start
	 *  - increment the matching duration_hist bucket
	 *  - increment errors if ctx->ret < 0
	 */
	struct syscall_stats *s;
	__u64 *start = NULL, key = target_key(&start), end, duration;

	if (!key)
		return 0;

	end = bpf_ktime_get_ns();
	s = this_cpu_stats();
	if (!s)
		return 0;

	/* Return status is known even if attachment missed the entry. */
	if (ctx->ret < 0)
		s->errors++;
	if (!start)
		start = bpf_map_lookup_elem(&syscall_start, &key);
	if (!start || !*start) {
		s->unmatched_exits++;
		return 0;
	}

	duration = end - *start;
	*start = 0;
	s->duration_hist[duration_bucket(duration)]++;
	return 0;
}

SEC("tracepoint/sched/sched_process_exit")
int on_thread_exit(void *ctx)
{
	/* TODO 4: Remove the exiting target thread's entry from syscall_start. */
	__u64 key = bpf_get_current_pid_tgid();

	/* Only target threads can have inserted a key; skip unrelated tasks once cached. */
	if (host_tgid && (key >> 32) != host_tgid)
		return 0;
	bpf_map_delete_elem(&syscall_start, &key);
	return 0;
}
