/* Run the production userspace reader against a deterministic per-CPU map. */
#include <assert.h>
#include <bpf/libbpf.h>
#define main observer_entry
#define bpf_map__lookup_elem lookup_fixture
static int lookup_fixture(const struct bpf_map *, const void *, size_t, void *, size_t, __u64);
#include "../observer/main.c"
#undef main

static int fail;
static int lookup_fixture(const struct bpf_map *map, const void *key, size_t klen,
			  void *data, size_t len, __u64 flags)
{
	struct syscall_stats *rows = data;

	(void)map;
	assert(klen == sizeof(__u32) && !*(__u32 *)key && !flags);
	assert(len == 3 * sizeof(*rows));
	if (fail)
		return -EIO;
	for (unsigned i = 0; i < 3; i++)
		rows[i] = (struct syscall_stats){
			.duration_hist = {i, i+1, 0, 1, 2}, .errors = i,
			.unmatched_exits = 2, .start_failures = i+1
		};
	return 0;
}

int main(void)
{
	struct syscall_stats rows[3], total = {.errors = 99};
	struct syscall_stats prev = {{1, 3, 0, 2, 1}, 1, 3, 4};
	struct syscall_stats expected = {{2, 3, 0, 1, 5}, 2, 3, 2};
	pid_t pid;

	assert(!read_totals(NULL, rows, 3, &total));
	stats_sub(&total, &prev);
	assert(!memcmp(&expected, &total, sizeof(total)));
	fail = 1;
	assert(read_totals(NULL, rows, 3, &total) == -EIO);
	assert(parse_pid("0", &pid) && parse_pid("12x", &pid));
	assert(!parse_pid("123", &pid) && pid == 123);
}
