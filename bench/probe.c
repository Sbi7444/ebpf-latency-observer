/* Two independent streams of cheap syscalls with occasional blocking calls. */
#define _GNU_SOURCE
#include <inttypes.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define WORKERS 2
#define CAPACITY (1u << 20)
#define BATCH 256
#define NS 1000000000ULL

struct worker {
	uint64_t calls;
	size_t count;
	uint64_t samples[CAPACITY];
};

static struct worker workers[WORKERS];
static pthread_barrier_t gate;
static uint64_t deadline;

static uint64_t now(clockid_t type)
{
	struct timespec ts;

	if (clock_gettime(type, &ts))
		abort();
	return ts.tv_sec * NS + ts.tv_nsec;
}

static void *run(void *arg)
{
	struct worker *w = arg;
	const struct timespec nap = {.tv_nsec = 2000000};

	pthread_barrier_wait(&gate);
	do {
		uint64_t start = now(CLOCK_MONOTONIC);
		syscall(SYS_gettid);
		uint64_t elapsed = now(CLOCK_MONOTONIC) - start;
		if (w->count < CAPACITY)
			w->samples[w->count++] = elapsed;
		for (int i = 1; i < BATCH; i++)
			syscall(SYS_gettid);
		w->calls += BATCH;
		if (w->calls % 32768 == 0 && nanosleep(&nap, NULL))
			abort();
	} while (now(CLOCK_MONOTONIC) < deadline);
	return NULL;
}

static int compare(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a;
	uint64_t y = *(const uint64_t *)b;
	return (x > y) - (x < y);
}

int main(int argc, char **argv)
{
	pthread_t threads[WORKERS];
	static uint64_t samples[WORKERS * CAPACITY];
	struct rusage usage;
	uint64_t calls = 0;
	size_t count = 0;
	int seconds = argc == 2 ? atoi(argv[1]) : 0;

	if (seconds < 1 || seconds > 60 || getchar() == EOF)
		return 1;
	if (pthread_barrier_init(&gate, NULL, WORKERS + 1))
		return 1;
	for (int i = 0; i < WORKERS; i++)
		if (pthread_create(&threads[i], NULL, run, &workers[i]))
			return 1;
	uint64_t cpu = now(CLOCK_PROCESS_CPUTIME_ID);
	uint64_t start = now(CLOCK_MONOTONIC);
	deadline = start + seconds * NS;
	pthread_barrier_wait(&gate);
	for (int i = 0; i < WORKERS; i++)
		if (pthread_join(threads[i], NULL))
			return 1;

	uint64_t wall = now(CLOCK_MONOTONIC) - start;
	cpu = now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
	if (getrusage(RUSAGE_SELF, &usage))
		return 1;
	for (int i = 0; i < WORKERS; i++) {
		calls += workers[i].calls;
		for (size_t j = 0; j < workers[i].count; j++)
			samples[count++] = workers[i].samples[j];
	}
	qsort(samples, count, sizeof(*samples), compare);
	printf("{\"calls\":%" PRIu64 ",\"wall_ns\":%" PRIu64
	       ",\"cpu_percent\":%.2f,\"peak_kib\":%ld,\"samples\":%zu,"
	       "\"p50_ns\":%" PRIu64 ",\"p99_ns\":%" PRIu64
	       ",\"p999_ns\":%" PRIu64 "}\n",
	       calls, wall, 100.0 * cpu / wall, usage.ru_maxrss, count,
	       samples[(count * 50 - 1) / 100], samples[(count * 99 - 1) / 100],
	       samples[(count * 999 - 1) / 1000]);
	return 0;
}
