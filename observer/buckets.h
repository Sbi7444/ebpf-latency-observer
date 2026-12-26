#pragma once
#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL

static __always_inline __u32 duration_bucket(__u64 ns)
{
	if (ns < 10 * NSEC_PER_USEC)
		return 0;

	if (ns < 100 * NSEC_PER_USEC)
		return 1;

	if (ns < NSEC_PER_MSEC)
		return 2;

	if (ns < 10 * NSEC_PER_MSEC)
		return 3;

	return 4;
}
