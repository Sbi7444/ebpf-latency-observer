static struct profile *cpu_profiles;

static const char *call_name(__u32 id)
{
	switch (id) {
#include "names.h"
	default: return "unknown";
	}
}

static int print_calls(int fd, int n, unsigned sample_every)
{
	static struct profile prev[1024];
	struct profile all = {};
	__u64 ops[3] = {}, bytes[3] = {}, timed = 0;
	__u32 id, *cursor = NULL;
	int count = 0;

	printf(",\"calls\":[");
	for (int j = 0; j < 1024 && !bpf_map_get_next_key(fd, cursor, &id); j++) {
		struct profile s = {};

		cursor = &id;
		if (id >= 1024)
			continue;
		if (bpf_map_lookup_elem(fd, &id, cpu_profiles))
			return -1;
		for (int i = 0; i < n; i++)
			combine(&s, &cpu_profiles[i]);
		interval(&s, &prev[id]);
		if (!s.count)
			continue;
		combine(&all, &s);
		__u64 call_timed = 0;
		for (int i = 0; i < 32; i++)
			call_timed += s.hist[i];
		timed += call_timed;
		unsigned kind = id < 512 ? io_kind[id] : 0;
		ops[kind] += s.count - s.errors;
		bytes[kind] += s.bytes;
		printf("%s{\"id\":%u,\"name\":\"%s\",\"count\":%llu,\"timed_count\":%llu,"
		       "\"errors\":%llu,\"total_ns\":%llu,\"max_ns\":%llu,\"bytes\":%llu,\"hist\":",
		       count++ ? "," : "", id, call_name(id), s.count, call_timed, s.errors,
		       s.total_ns, s.max_ns, s.bytes);
		histogram(s.hist, 32);
		putchar('}');
	}
	printf("],\"syscall_count\":%llu,\"timed_syscall_count\":%llu,\"sample_every\":%u,"
	       "\"slow_count\":%llu,\"syscall_duration_histogram\":",
	       all.count, timed, sample_every ? sample_every : 1, all.slow);
	histogram(all.coarse, 5);
	printf(",\"read_ops\":%llu,\"read_bytes\":%llu,\"write_ops\":%llu,\"write_bytes\":%llu",
	       ops[1], bytes[1], ops[2], bytes[2]);
	return 0;
}
