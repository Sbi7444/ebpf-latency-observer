/* Compile the actual core hooks as host C with controlled helper results. */
#define BPF_NO_PRESERVE_ACCESS_INDEX
#include "vmlinux.h"
const volatile __u32 target_tgid = 42;
const volatile __u64 ns_dev = 11, ns_ino = 22;
#include "../observer/observer.bpf.c"

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
static struct task_struct leader_task, worker_task;
static struct syscall_stats cpus[2];
static __u64 starts[2], instant = 100;
static int cpu_index, worker_index, failure, wrong_ns, resolves;
static __u32 visible = 42, current_tgid = 999;

static __u64 identity(void) { return ((__u64)current_tgid << 32) | (100 + worker_index); }
static __u64 stamp(void) { return instant; }
static __u64 current_task(void) { return (__u64)(unsigned long)&worker_task; }

static long read_kernel(void *dst, __u32 size, const void *src)
{
	__builtin_memcpy(dst, src, size);
	return 0;
}

static long resolve(__u64 dev, __u64 ino, struct bpf_pidns_info *p, __u32 len)
{
	resolves++;
	if (wrong_ns || dev != 11 || ino != 22 || len != sizeof(*p))
		return -1;
	p->tgid = visible;
	return 0;
}

static bool exists[2];

static void *find(void *map, const void *key)
{
	if (map == &stats)
		return &cpus[cpu_index];
	if (*(__u64 *)key != identity() || !exists[worker_index])
		return NULL;
	return &starts[worker_index];
}

static long put(void *map, const void *key, const void *value, __u64 flags)
{
	if (failure || *(__u64 *)key != identity())
		return -1;
	exists[worker_index] = true;
	starts[worker_index] = *(__u64 *)value;
	return 0;
}

static long erase(void *map, const void *key)
{
	if (*(__u64 *)key == identity()) {
		exists[worker_index] = false;
		starts[worker_index] = 0;
	}
	return 0;
}

int main(void)
{
	struct trace_event_raw_sys_exit ctx = {.ret = -9};
	bpf_get_ns_current_pid_tgid = resolve;
	bpf_get_current_pid_tgid = identity;
	bpf_get_current_task = current_task;
	bpf_probe_read_kernel = read_kernel;
	bpf_ktime_get_ns = stamp;
	bpf_map_update_elem = put;
	bpf_map_lookup_elem = find;
	bpf_map_delete_elem = erase;
	leader_task.start_boottime = 77;
	worker_task.group_leader = &leader_task;
	wrong_ns = 1;
	on_sys_enter(NULL);
	CHECK(!starts[0]);
	wrong_ns = 0;
	visible = 999;
	on_sys_enter(NULL);
	CHECK(!starts[0]);
	visible = 42;
	on_sys_enter(NULL);
	worker_index = 1;
	instant = 200;
	on_sys_enter(NULL);
	cpu_index = 1;
	instant = 10100;
	on_sys_exit(&ctx);
	CHECK(!starts[1] && starts[0] == 100 && cpus[1].duration_hist[0] == 1);
	worker_index = 0;
	on_sys_exit(&ctx);
	CHECK(cpus[1].duration_hist[1] == 1 && cpus[1].errors == 2);
	failure = 1;
	/* Force a new thread slot so update_elem failure is exercised. */
	exists[0] = false;
	on_sys_enter(NULL);
	on_sys_exit(&ctx);
	CHECK(cpus[1].start_failures == 1 && cpus[1].unmatched_exits == 1);
	CHECK(cpus[1].errors == 3 && !cpus[0].errors);
	failure = 0;
	on_sys_enter(NULL);
	/* Only the initial miss resolved PID namespace; cached hits skipped it. */
	int before = resolves;
	current_tgid = 555;
	on_sys_enter(NULL);
	CHECK(resolves == before);
	on_thread_exit(NULL);
	CHECK(exists[0] && starts[0]); /* An unrelated exit must leave the target intact. */
	current_tgid = 999;
	on_thread_exit(NULL);
	CHECK(!exists[0] && !starts[0]);
	/* A reused host TGID must fall back to namespace resolution. */
	leader_task.start_boottime = 88;
	visible = 555;
	on_sys_enter(NULL);
	CHECK(resolves == before + 1 && !exists[0]);
	return 0;
}
