#pragma once
#include <string.h>

#define KEEP 2048
#define KEEP_MAX 65536
#define TOP 16

/*
 * One interval of received records. Transitions are kept in arrival order up
 * to limit (KEEP when zero). The TOP longest slow calls are kept separately.
 */
struct batch {
	struct profiler_event changes[KEEP_MAX], slow[TOP];
	unsigned count, retained, limit;
	__u64 skipped, malformed, slow_seen;
};

static int receive(void *ctx, void *data, size_t size)
{
	struct batch *b = ctx;
	struct profiler_event e;

	if (size != sizeof(e))
		goto invalid;
	memcpy(&e, data, size);
	if (e.version != 1 || !e.kind || e.kind >= KIND_COUNT)
		goto invalid;
	if (e.kind != SLOW) {
		if (b->count < (b->limit ? b->limit : KEEP))
			b->changes[b->count++] = e;
		else
			b->skipped++;
		return 0;
	}
	b->slow_seen++;
	unsigned i = b->retained;
	if (i == TOP && e.duration_ns <= b->slow[TOP - 1].duration_ns)
		return 0;
	if (i < TOP)
		b->retained++;
	else
		i--;
	while (i && b->slow[i - 1].duration_ns < e.duration_ns) {
		b->slow[i] = b->slow[i - 1];
		i--;
	}
	b->slow[i] = e;
	return 0;
invalid:
	b->malformed++;
	return 0;
}
