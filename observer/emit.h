#pragma once
const volatile bool tracing, slow_only, capture_stacks;
/* Scheduler transitions per interval. Zero disables the budget. */
const volatile __u32 keep;
/* Transitions reserved this interval. User space resets it after each sample. */
__u64 produced;
struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 1 << 22);
} events SEC(".maps");

#define MAX_STACK_DEPTH 32
struct {
	__uint(type, BPF_MAP_TYPE_STACK_TRACE);
	__uint(key_size, sizeof(__u32));
	__uint(value_size, MAX_STACK_DEPTH * sizeof(__u64));
	__uint(max_entries, 1024);
} stacks SEC(".maps");

static __always_inline void emit(void *ctx, struct totals *a, struct thread *t, int kind,
				 __u64 now, int cpu, __u64 duration, long ret)
{
	if (!tracing || (slow_only && kind != SLOW))
		return;
	/*
	 * User space retains at most keep transitions per interval, so stop
	 * producing them once that many were reserved. Aggregates are already
	 * updated. Concurrent CPUs can overshoot by at most one event each.
	 */
	if (kind != SLOW && keep) {
		if (produced >= keep) {
			a->throttled++;
			return;
		}
		__sync_fetch_and_add(&produced, 1);
	}
	struct profiler_event *e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
	if (!e) {
		a->lost++;
		return;
	}
	*e = (struct profiler_event){
		.version = 1, .kind = kind, .ts = now, .tid = t->tid,
		.cpu = cpu, .id = t->call_id, .fd = -1, .stack_id = -1,
		.duration_ns = duration, .ret = ret, .unknown_ns = duration,
	};
	if (kind == SLOW) {
#ifdef HAS_X86_FD
		if (t->call_id < sizeof(io_kind) && io_kind[t->call_id])
			e->fd = t->fd;
#endif
		if (capture_stacks && ctx) {
			long sid = bpf_get_stackid(ctx, &stacks, BPF_F_USER_STACK);
			if (sid >= 0)
				e->stack_id = (__s32)sid;
			else
				a->stack_failures++;
		}
		explain(t, e);
	}
	bpf_ringbuf_submit(e, BPF_RB_NO_WAKEUP);
}
