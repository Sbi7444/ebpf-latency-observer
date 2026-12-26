#pragma once

enum phase { UNOBSERVED, RUNNING, READY, BLOCKED, EXITED };
struct resource_key {
	__u64 ino;
	__u32 dev, type;
};
struct resource_counts {
	__u64 ops[2], bytes[2];
};

struct thread {
	struct resource_key resource;
	__u64 minor, major;
	__s32 fd;
	__u64 born, since, off_since;
	__u64 start, on, waiting, asleep;
	__u32 call_id;
	__u64 run_ns, ready_ns, blocked_ns, switches, migrations, errors, seq;
	__u32 tid, state, cpu;
};

struct totals {
	__u64 requests, latency_ns, block_failed;
	__u64 run, ready, blocked, off, switches, migrations, failures;
	__u64 minor, major, fault_samples, rss_pages, rss_ts;
	__u64 missing, negative, lost, throttled, stack_failures;
	__u64 ready_hist[5], off_hist[5];
};

/* Charge the interval ending at this transition, never time before discovery. */
static inline void advance(struct thread *t, struct totals *a, __u32 state, __u64 now)
{
	__u64 delta = now >= t->since ? now - t->since : 0;

	/* Only charge portions overlapping a call and supported by both edges. */
	if (t->start && now >= t->start) {
		__u64 span = t->since < t->start ? now - t->start : delta;

		if (t->state == RUNNING && (state == BLOCKED || state == READY))
			t->on += span;
		else if (t->state == READY && state == RUNNING)
			t->waiting += span;
		else if (t->state == BLOCKED && state == READY)
			t->asleep += span;
	}
	if (t->state == RUNNING) {
		t->run_ns += delta;
		a->run += delta;
	} else if (t->state == READY) {
		t->ready_ns += delta;
		a->ready += delta;
		if (state == RUNNING)
			a->ready_hist[duration_bucket(delta)]++;
	} else if (t->state == BLOCKED && state == READY) {
		t->blocked_ns += delta;
		a->blocked += delta;
	}
	if (state == RUNNING && t->off_since && now >= t->off_since) {
		delta = now - t->off_since;
		a->off += delta;
		a->off_hist[duration_bucket(delta)]++;
		t->off_since = 0;
	}
	t->since = now;
	t->state = state;
}

struct profile {
	__u64 count, errors, total_ns, max_ns, slow, bytes;
	__u64 hist[32], coarse[5];
};

static inline unsigned log_bucket(__u64 ns)
{
	unsigned n = 0;

	if (ns >> 32)
		return 31;
	if (ns >> 16) { n += 16; ns >>= 16; }
	if (ns >> 8) { n += 8; ns >>= 8; }
	if (ns >> 4) { n += 4; ns >>= 4; }
	if (ns >> 2) { n += 2; ns >>= 2; }
	return n + (ns >> 1);
}

static inline void record_call(struct profile *p, __u64 ns, long ret, __u64 threshold)
{
	p->count++;
	p->total_ns += ns;
	p->errors += ret < 0;
	p->slow += ns >= threshold;
	if (ns > p->max_ns)
		p->max_ns = ns;
	p->hist[log_bucket(ns) & 31]++; /* Explicit bound for the BPF verifier. */
	p->coarse[duration_bucket(ns)]++;
}

#ifndef __VMLINUX_H__
static inline void combine(struct profile *s, const struct profile *v)
{
	s->count += v->count;
	s->errors += v->errors;
	s->total_ns += v->total_ns;
	s->bytes += v->bytes;
	s->slow += v->slow;
	if (v->max_ns > s->max_ns)
		s->max_ns = v->max_ns;
	for (int i = 0; i < 32; i++)
		s->hist[i] += v->hist[i];
	for (int i = 0; i < 5; i++)
		s->coarse[i] += v->coarse[i];
}

static inline void interval(struct profile *s, struct profile *prev)
{
	struct profile cur = *s;
	s->count -= prev->count;
	s->errors -= prev->errors;
	s->total_ns -= prev->total_ns;
	s->bytes -= prev->bytes;
	s->slow -= prev->slow;
	for (int i = 0; i < 32; i++)
		s->hist[i] -= prev->hist[i];
	for (int i = 0; i < 5; i++)
		s->coarse[i] -= prev->coarse[i];
	*prev = cur;
}
#endif

enum kind { STARTED = 5, WAKE, MIGRATE, SLOW, KIND_COUNT };
struct profiler_event {
	__u64 ts;
	__u32 tid;
	__s32 cpu;
	__u16 version, kind;
	__u32 id;
	__s32 fd, stack_id;
	__s64 ret;
	__u64 duration_ns, run_ns, ready_ns, blocked_ns, unknown_ns;
};

static inline void explain(const struct thread *t, struct profiler_event *e)
{
	__u64 run = t->on, left = e->duration_ns;

	e->unknown_ns = left;
	if (t->state == RUNNING && t->since <= e->ts) {
		__u64 from = t->since < t->start ? t->start : t->since;
		run += e->ts - from;
	}
	if (run > left || t->waiting > left - run || t->asleep > left - run - t->waiting)
		return;
	e->run_ns = run;
	e->ready_ns = t->waiting;
	e->blocked_ns = t->asleep;
	e->unknown_ns = left - run - t->waiting - t->asleep;
}
