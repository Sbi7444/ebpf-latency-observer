#include <assert.h>
#include <linux/types.h>
#include "../observer/buckets.h"
#include "../observer/profiler.h"
#include "../observer/transport.h"

int main(void)
{
	static struct batch b;
	struct profiler_event e = {.kind = SLOW};
	receive(&b, &e, 1);
	receive(&b, &e, sizeof(e));
	assert(b.malformed == 2);
	e.version = 1;
	for (unsigned i = 0; i < 50; i++) {
		e.duration_ns = i;
		receive(&b, &e, sizeof(e));
	}
	assert(b.retained == TOP && b.slow[0].duration_ns == 49);
	assert(b.slow[TOP - 1].duration_ns == 50 - TOP);
	e.kind = WAKE;
	for (int i = 0; i < KEEP + 3; i++)
		receive(&b, &e, sizeof(e));
	assert(b.count == KEEP && b.skipped == 3);
	assert(b.slow_seen == 50);
	static struct batch small = {.limit = 4};
	for (int i = 0; i < 6; i++)
		receive(&small, &e, sizeof(e));
	assert(small.count == 4 && small.skipped == 2 && !small.malformed);
}
