#include <assert.h>
#include <linux/types.h>
#include "../observer/buckets.h"

int main(void)
{
	__u64 limits[] = {10000, 100000, 1000000, 10000000};

	assert(duration_bucket(0) == 0);
	for (unsigned i = 0; i < 4; i++) {
		assert(duration_bucket(limits[i] - 1) == i);
		assert(duration_bucket(limits[i]) == i + 1);
	}
	assert(duration_bucket(~0ULL) == 4);
}
