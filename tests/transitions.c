#include <assert.h>
#include <linux/types.h>
#include "../observer/buckets.h"
#include "../observer/profiler.h"

int main(void)
{
	struct thread t = {};
	struct totals a = {};

	advance(&t, &a, RUNNING, 100);
	t.off_since = 105;
	advance(&t, &a, BLOCKED, 105);
	advance(&t, &a, READY, 115);
	t.cpu = 3;
	advance(&t, &a, RUNNING, 121);
	t.off_since = 130;
	advance(&t, &a, READY, 130);
	advance(&t, &a, RUNNING, 135);
	assert(a.run == 14 && a.ready == 11 && a.blocked == 10 && a.off == 21);
	assert(a.off_hist[0] == 2 && a.ready_hist[0] == 2);
	advance(&t, &a, BLOCKED, 140);
	advance(&t, &a, RUNNING, 150); /* Missing wakeup leaves time unattributed. */
	assert(t.blocked_ns == 10);
	advance(&t, &a, EXITED, 151);
	assert(t.run_ns == 20);
}
