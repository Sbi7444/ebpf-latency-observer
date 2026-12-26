#include <assert.h>
#include <linux/types.h>
#include "../observer/buckets.h"
#include "../observer/profiler.h"

int main(void)
{
	struct profile a = {}, b = {}, prev = {}, sum = {};
	assert(!log_bucket(0) && log_bucket(~0ULL) == 31);
	for (unsigned i = 1; i < 32; i++) {
		assert(log_bucket(1ULL << i) == i);
		assert(log_bucket((1ULL << i) - 1) == i - 1);
	}
	record_call(&a, 500, -9, 1000);
	record_call(&b, 1000, 0, 1000);
	combine(&sum, &a);
	combine(&sum, &b);
	interval(&sum, &prev);
	assert(sum.errors == 1 && sum.count == 2 && sum.slow == 1 && sum.total_ns == 1500);
	record_call(&sum, 23, 0, 1000);
	interval(&sum, &prev);
	assert(sum.count == 1 && !sum.errors && !sum.slow && sum.max_ns == 1000);
	assert(sum.hist[4] == 1 && sum.coarse[0] == 1);
}
