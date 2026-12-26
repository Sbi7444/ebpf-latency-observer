/* Exercise both production JSON writers without BPF privileges. */
#include <assert.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#define main profiler_entry
#define bpf_map__fd(m) ((int)(long)(m))
#define bpf_map_get_next_key test_next
#define bpf_map_lookup_elem test_lookup
static int test_lookup(int, const void *, void *);
static int test_next(int, const void *, void *);
#include "../observer/profiler.c"
#undef main
#undef bpf_map_lookup_elem
#undef bpf_map_get_next_key
#undef bpf_map__fd
#define main baseline_entry
#include "../observer/main.c"
#undef main

static int test_next(int fd, const void *cursor, void *next)
{
	*(__u32 *)next = fd == 2 ? 17 : 0;
	return cursor ? -1 : 0;
}

static int test_lookup(int fd, const void *key, void *out)
{
	(void)key;
	if (fd == 1) {
		struct totals *a = out;
		a[1].run = 400;
		a[1].lost = 2;
		a[1].throttled = 5;
	} else if (fd == 2) {
		*(struct thread *)out = (struct thread){.tid = 17, .state = BLOCKED};
	} else {
		struct profile *p = out;
		record_call(&p[1], 1000001, 0, 1000000);
	}
	return 0;
}

int main(void)
{
	struct syscall_stats stats = {.duration_hist = {1, 2, 3, 4, 5}};
	struct profiler_bpf obj = {};
	struct profiler_bpf__rodata config = {.target = 17};
	struct totals rows[2] = {};
	struct profile profiles[2] = {};
	struct profiler_event transition = {.kind = WAKE, .version = 1, .tid = 17, .ts = 1500000};
	struct profiler_event event = {.kind = SLOW, .version = 1, .tid = 17,
		.ts = 2000000, .duration_ns = 1000001, .unknown_ns = 1000001};

	print_sample(17, &stats);
	obj.rodata = &config;
	obj.maps.counts = (void *)1;
	obj.maps.threads = (void *)2;
	obj.maps.profiles = (void *)3;
	cpu_profiles = profiles;
	receive(&batch, &transition, sizeof(transition));
	receive(&batch, &event, sizeof(event));
	assert(!sample(&obj, 2, rows, 1000000000, 1000000000, "trace"));
	assert(!sample(&obj, 2, rows, 2000000000, 1000000000, "trace"));
}
