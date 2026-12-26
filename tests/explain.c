#include <assert.h>
#include <linux/types.h>
#include "../observer/buckets.h"
#include "../observer/profiler.h"

int main(void)
{
	struct thread t = {.since = 50, .state = RUNNING, .start = 100};
	struct totals a = {};
	struct profiler_event e = {.ts = 120, .duration_ns = 20};

	explain(&t, &e);
	assert(e.run_ns == 20 && !e.unknown_ns);
	advance(&t, &a, BLOCKED, 101);
	advance(&t, &a, READY, 109);
	advance(&t, &a, RUNNING, 112);
	advance(&t, &a, READY, 114);
	advance(&t, &a, RUNNING, 116);
	advance(&t, &a, BLOCKED, 117);
	advance(&t, &a, RUNNING, 119);
	explain(&t, &e);
	assert(e.run_ns == 5 && e.ready_ns == 5 && e.blocked_ns == 8 && e.unknown_ns == 2);
	t.on = 999;
	e = (struct profiler_event){.ts = 120, .duration_ns = 20};
	explain(&t, &e);
	assert(e.unknown_ns == 20 && !e.run_ns);
}
