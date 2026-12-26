#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>
#include "buckets.h"
#include "profiler.h"

char LICENSE[] SEC("license") = "Dual BSD/GPL";
const volatile __u32 target, ns_inode;
const volatile __u8 io_kind[512];
const volatile __u32 sample_mask;
__u32 host_tgid;
__u64 host_born;

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 4096);
	__type(key, __u32);
	__type(value, struct thread);
} threads SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct totals);
} counts SEC(".maps");

const volatile bool economy;

static __always_inline struct totals *local(void)
{
	__u32 zero = 0;
	return bpf_map_lookup_elem(&counts, &zero);
}

struct economy_cpu {
	__u64 start, seq;
	__u32 tid, call_id;
};

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct economy_cpu);
} fast_cpu SEC(".maps");

#include "emit.h"

/* Resolve the event subject, which may be unrelated to current. */
static __always_inline __u32 local_id(struct task_struct *task)
{
	struct pid *p = task->thread_pid;
	struct upid id = {};
	if (!p)
		return 0;
	unsigned level = p->level;

	if (level > 32)
		return 0;
	if (bpf_core_read(&id, sizeof(id), &p->numbers[0] + level))
		return 0;
	if (!id.ns || BPF_CORE_READ(id.ns, ns.inum) != ns_inode)
		return 0;
	return id.nr;
}

const volatile bool follow_tree;
__u64 descendants, tree_errors;
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 4096);
	__type(key, __u32);
	__type(value, __u64);
} family SEC(".maps");

static __always_inline bool matches(struct task_struct *task)
{
	__u32 group = task->tgid;

	if (!group)
		return false;
	if (host_tgid) {
		if (group != host_tgid) {
			if (!follow_tree)
				return false;
			__u64 *born = bpf_map_lookup_elem(&family, &group);
			return born && task->group_leader &&
			       *born == task->group_leader->start_boottime;
		}
		if (task->group_leader && task->group_leader->start_boottime == host_born)
			return true;
	}
	if (!task->group_leader || local_id(task->group_leader) != target)
		return false;
	host_born = task->group_leader->start_boottime;
	host_tgid = group;
	return true;
}

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 8192);
	__type(key, __u64);
	__type(value, __u64);
} issued SEC(".maps");

SEC("tp_btf/block_rq_issue")
int BPF_PROG(obs_block_issue, struct request *rq)
{
	__u64 key = (__u64)rq, now = bpf_ktime_get_ns();
	if (!matches(bpf_get_current_task_btf())) {
		/* A reissue can change the issuing task. */
		if (bpf_map_lookup_elem(&issued, &key))
			bpf_map_delete_elem(&issued, &key);
	} else if (bpf_map_update_elem(&issued, &key, &now, BPF_ANY)) {
		struct totals *a = local();
		if (a)
			a->block_failed++;
	}
	return 0;
}

SEC("tp_btf/block_rq_complete")
int BPF_PROG(obs_block_done, struct request *rq, blk_status_t status, unsigned int bytes)
{
	__u64 key = (__u64)rq;
	__u64 *start = bpf_map_lookup_elem(&issued, &key);
	if (!start || bytes < rq->__data_len)
		return 0;
	__u64 elapsed = bpf_ktime_get_ns() - *start;
	bpf_map_delete_elem(&issued, &key);
	struct totals *a = local();
	if (a) {
		a->requests++;
		a->latency_ns += elapsed;
	}
	return 0;
}

static __always_inline struct thread *lookup_key(struct task_struct *task, __u32 key, struct totals *a)
{
	struct thread *t = bpf_map_lookup_elem(&threads, &key);

	if (!t || (task && t->born != task->start_boottime)) {
		if (!task)
			task = bpf_get_current_task_btf();
		if (t && t->born == task->start_boottime)
			return t;
		struct thread initial = {.born = task->start_boottime, .tid = local_id(task)};
#ifdef HAS_TASK_FAULTS
		initial.minor = task->min_flt;
		initial.major = task->maj_flt;
#endif
		if (!initial.tid || bpf_map_update_elem(&threads, &key, &initial, BPF_ANY)) {
			a->failures++;
			return NULL;
		}
		t = bpf_map_lookup_elem(&threads, &key);
	}
	return t;
}

static __always_inline struct thread *lookup(struct task_struct *task, struct totals *a)
{
	return lookup_key(task, task->pid, a);
}

/* Sample on deschedule or exit, outside the per-call hot path. */
static __always_inline void memory(struct task_struct *p, struct thread *t,
				   struct totals *a, __u64 now)
{
#ifdef HAS_TASK_FAULTS
	__u64 minor = p->min_flt, major = p->maj_flt;
	if (minor >= t->minor && major >= t->major) {
		a->minor += minor - t->minor;
		a->major += major - t->major;
		a->fault_samples++;
	}
	t->minor = minor;
	t->major = major;
#endif
#ifdef HAS_FOLDED_RSS
	struct mm_struct *mm = p->mm;
	if (mm && (!follow_tree || p->tgid == host_tgid)) {
		/* Per-CPU residuals are excluded. Never report an empty fold as zero RSS. */
		__s64 pages = mm->rss_stat[MM_ANONPAGES].count +
			      mm->rss_stat[MM_FILEPAGES].count + mm->rss_stat[MM_SHMEMPAGES].count;
		a->rss_pages = pages > 0 ? pages : 0;
		a->rss_ts = now;
	}
#endif
}

static __always_inline void change(struct task_struct *task, int state, __u64 now)
{
	struct totals *a = local();
	struct thread *t;

	if (!a)
		return;
	t = lookup(task, a);
	if (!t || t->state == EXITED)
		return;
	if (state == RUNNING || state == EXITED)
		t->cpu = bpf_get_smp_processor_id();
	else if (state == READY && t->state == READY)
		return;
	if (state == EXITED)
		memory(task, t, a, now);
	advance(t, a, state, now);
	int kind = state == UNOBSERVED ? STARTED : state == READY ? WAKE : state;
	emit(NULL, a, t, kind, now, state == RUNNING || state == EXITED ? (int)t->cpu : -1, 0, 0);
}

SEC("tp_btf/sched_switch")
int BPF_PROG(sw, bool preempt, struct task_struct *prev, struct task_struct *next,
	     unsigned int prev_state)
{
	bool out = matches(prev), in = matches(next);
	if (!out && !in)
		return 0;
	__u64 now = bpf_ktime_get_ns();

	if (out) {
		struct totals *a = local();
		struct thread *t = a ? lookup(prev, a) : NULL;

		if (t) {
			if (t->state != EXITED)
				memory(prev, t, a, now);
			a->switches++;
			t->switches++;
			if (t->state != EXITED) {
				t->cpu = bpf_get_smp_processor_id();
				t->off_since = now;
				advance(t, a, preempt || !prev_state ? READY : BLOCKED, now);
				emit(NULL, a, t, t->state, now, t->cpu, 0, 0);
			}
		}
	}
	if (in)
		change(next, RUNNING, now);
	return 0;
}

SEC("tp_btf/sched_wakeup")
int BPF_PROG(wake, struct task_struct *p)
{
	if (!economy && matches(p))
		change(p, READY, bpf_ktime_get_ns());
	return 0;
}

SEC("tp_btf/sched_wakeup_new")
int BPF_PROG(first_wake, struct task_struct *p)
{
	if (!economy && matches(p))
		change(p, READY, bpf_ktime_get_ns());
	return 0;
}

SEC("tp_btf/sched_migrate_task")
int BPF_PROG(move_cpu, struct task_struct *p, int dest)
{
	if (!economy && matches(p)) {
		struct totals *a = local();
		struct thread *t = a ? lookup(p, a) : NULL;

		if (t) {
			t->migrations++;
			a->migrations++;
			emit(NULL, a, t, MIGRATE, bpf_ktime_get_ns(), dest, 0, 0);
		}
	}
	return 0;
}

SEC("tp_btf/sched_process_fork")
int BPF_PROG(created, struct task_struct *parent, struct task_struct *child)
{
	if (follow_tree && child->pid == child->tgid && matches(parent) && local_id(child)) {
		__u32 group = child->tgid;
		__u64 born = child->start_boottime;
		if (bpf_map_update_elem(&family, &group, &born, BPF_ANY))
			__sync_fetch_and_add(&tree_errors, 1);
		else
			__sync_fetch_and_add(&descendants, 1);
	}
	if (matches(child))
		change(child, UNOBSERVED, bpf_ktime_get_ns());
	return 0;
}

SEC("tp_btf/sched_process_exit")
int BPF_PROG(terminated, struct task_struct *p)
{
	if (matches(p))
		change(p, EXITED, bpf_ktime_get_ns());
	return 0;
}

const volatile __u64 threshold;
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1024);
	__type(key, __u32);
	__type(value, struct profile);
} profiles SEC(".maps");

static __always_inline struct thread *matched_thread(struct totals **out)
{
	__u64 id = bpf_get_current_pid_tgid();
	__u32 tgid = id >> 32;

	if (!tgid)
		return NULL;
	if (host_tgid && !follow_tree) {
		if (tgid != host_tgid)
			return NULL;
		__u32 key = (__u32)id;
		struct thread *t = bpf_map_lookup_elem(&threads, &key);
		if (t && t->state != EXITED) {
			struct totals *a = local();
			if (!a)
				return NULL;
			*out = a;
			return t;
		}
	}
	struct task_struct *p = bpf_get_current_task_btf();
	if (!matches(p))
		return NULL;
	struct totals *a = local();
	if (!a)
		return NULL;
	*out = a;
	return lookup_key(p, (__u32)id, a);
}

const volatile bool resources_enabled;
__u64 resource_errors;
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 1024);
	__type(key, struct resource_key);
	__type(value, struct resource_counts);
} resources SEC(".maps");

static __always_inline void identify(struct thread *t)
{
	struct task_struct *task = bpf_get_current_task_btf();
	struct fdtable *table = BPF_CORE_READ(task, files, fdt);
	struct file *file = NULL;
	t->resource.type = 0;
	if (!table || (__u32)t->fd >= BPF_CORE_READ(table, max_fds))
		return;
	struct file **fds = BPF_CORE_READ(table, fd);
	if (bpf_probe_read_kernel(&file, sizeof(file), fds + (__u32)t->fd) || !file)
		return;
	struct inode *inode = BPF_CORE_READ(file, f_inode);
	t->resource.ino = BPF_CORE_READ(inode, i_ino);
	t->resource.dev = BPF_CORE_READ(inode, i_sb, s_dev);
	t->resource.type = BPF_CORE_READ(inode, i_mode) & 0170000;
}

static __always_inline void account_resource(struct thread *t, __u32 dir, long ret)
{
	struct resource_counts zero = {}, *v;
	if (!t->resource.type)
		goto failed;
	v = bpf_map_lookup_elem(&resources, &t->resource);
	if (!v) {
		bpf_map_update_elem(&resources, &t->resource, &zero, BPF_NOEXIST);
		v = bpf_map_lookup_elem(&resources, &t->resource);
	}
	if (v) {
		__sync_fetch_and_add(&v->ops[dir & 1], 1);
		__sync_fetch_and_add(&v->bytes[dir & 1], ret);
		return;
	}
failed:
	__sync_fetch_and_add(&resource_errors, 1);
}

SEC("tp_btf/sys_enter")
int BPF_PROG(enter_call, struct pt_regs *regs, long id)
{
	if (economy && host_tgid) {
		__u64 pid_tgid = bpf_get_current_pid_tgid();
		if ((pid_tgid >> 32) != host_tgid)
			return 0;
		__u32 zero = 0;
		struct economy_cpu *c = bpf_map_lookup_elem(&fast_cpu, &zero);
		if (!c)
			return 0;
		c->tid = (__u32)pid_tgid;
		c->call_id = id;
		c->seq++;
		if (sample_mask && (c->seq & sample_mask)) {
			c->start = 0;
			return 0;
		}
		c->start = bpf_ktime_get_ns();
		return 0;
	}
	struct totals *a = NULL;
	struct thread *t = matched_thread(&a);

	if (t) {
		if (resources_enabled && (unsigned long)id < sizeof(io_kind) && io_kind[id]) {
#ifdef HAS_X86_FD
			t->fd = regs->di;
			identify(t);
#endif
		}
		t->seq++;
		if (sample_mask && (t->seq & sample_mask)) {
			t->start = 0;
			t->call_id = id;
			return 0;
		}
		__u64 now = bpf_ktime_get_ns();

		if (t->state != RUNNING) {
			t->state = RUNNING;
			t->since = now;
			t->cpu = bpf_get_smp_processor_id();
		}
		t->start = now;
		t->on = t->waiting = t->asleep = 0;
		t->call_id = id;
#ifdef HAS_X86_FD
		if (tracing && (unsigned long)id < sizeof(io_kind) && io_kind[id])
			t->fd = regs->di;
#endif
	}
	return 0;
}

SEC("tp_btf/sys_exit")
int BPF_PROG(exit_call, struct pt_regs *regs, long ret)
{
	if (economy && host_tgid) {
		__u64 pid_tgid = bpf_get_current_pid_tgid();
		if ((pid_tgid >> 32) != host_tgid)
			return 0;
		__u32 zero = 0;
		struct economy_cpu *c = bpf_map_lookup_elem(&fast_cpu, &zero);
		struct totals *a = local();
		if (!c || !a)
			return 0;
		if (ret < 0)
			a->negative++;
		__u32 id = c->call_id;
		struct profile *p = id < 1024 ? bpf_map_lookup_elem(&profiles, &id) : NULL;
		if (!p) {
			a->failures++;
			return 0;
		}
		if (c->tid == (__u32)pid_tgid && c->start) {
			__u64 ns = bpf_ktime_get_ns() - c->start;
			c->start = 0;
			record_call(p, ns, ret, threshold);
		} else {
			p->count++;
			p->errors += ret < 0;
		}
		if (ret > 0 && id < sizeof(io_kind) && io_kind[id])
			p->bytes += ret;
		return 0;
	}
	struct totals *a = NULL;
	struct thread *t = matched_thread(&a);

	if (!t)
		return 0;
	if (ret < 0) {
		t->errors++;
		a->negative++;
	}
	__u32 id = t->call_id;
	if (resources_enabled && ret >= 0 && id < sizeof(io_kind) && io_kind[id] &&
	    (t->start || (t->seq & sample_mask)))
		account_resource(t, io_kind[id] - 1, ret);
	if (sample_mask && (t->seq & sample_mask)) {
		if (id < 1024) {
			struct profile *p = bpf_map_lookup_elem(&profiles, &id);

			if (p) {
				p->count++;
				p->errors += ret < 0;
				if (ret > 0 && id < sizeof(io_kind) && io_kind[id])
					p->bytes += ret;
			}
		}
		return 0;
	}
	if (!t->start) {
		a->missing++;
		return 0;
	}
	__u64 now = bpf_ktime_get_ns();
	__u64 ns = now - t->start;
	struct profile *p = id < 1024 ? bpf_map_lookup_elem(&profiles, &id) : NULL;

	if (ns >= threshold)
		emit(ctx, a, t, SLOW, now, bpf_get_smp_processor_id(), ns, ret);
	t->start = 0;
	if (p) {
		record_call(p, ns, ret, threshold);
		if (ret > 0 && id < sizeof(io_kind) && io_kind[id])
			p->bytes += ret;
	} else {
		a->failures++;
	}
	return 0;
}
