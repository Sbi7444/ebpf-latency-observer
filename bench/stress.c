/* Bounded, single-process workload. All threads are visible under one TGID. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static FILE *deliveries;
static unsigned outstanding;
static int channel[2];
static const char *mode;
static uint64_t begin, deadline;
static unsigned long count[4], worst[4];
/* The demo replays these scenarios in equal consecutive phases. */
static const char *const phases[] = {"slow", "cpu", "bursts", "scheduler", "backpressure", "mixed"};

static uint64_t now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static int scenario(const char *s)
{
	if (strcmp(mode, "demo"))
		return !strcmp(mode, s);
	uint64_t t = now();
	size_t n = sizeof(phases) / sizeof(*phases);
	size_t i = t >= deadline ? n - 1 : (t - begin) * n / (deadline - begin);
	return !strcmp(phases[i], s);
}

static void check(int ok)
{
	if (!ok) {
		perror("stress");
		exit(1);
	}
}

static void *load(void *arg)
{
	(void)arg;
	volatile uint64_t n = 1;
	while (now() < deadline) {
		if (!scenario("cpu") && !scenario("scheduler")) {
			usleep(5000); /* Demo phase without CPU load. */
			continue;
		}
		for (int i = 0; i < 5000; i++)
			n = 3 * n + 1;
		if (scenario("scheduler"))
			sched_yield();
	}
	return NULL;
}

static void *receive(void *arg)
{
	long i = (long)arg;
	uint64_t packet[16];
	volatile unsigned char *pages = NULL;
	size_t size = 32UL << 20;
	if (scenario("memory")) {
		pages = malloc(size);
		check(pages != NULL);
	}
	for (;;) {
		ssize_t n = recv(channel[1], packet, sizeof(packet), 0);
		if (!n)
			break;
		check(n == sizeof(packet));
		uint64_t end = now();
		unsigned long delay = end - packet[0];
		if (deliveries) {
			unsigned depth = __atomic_fetch_sub(&outstanding, 1, __ATOMIC_RELAXED);
			check(fprintf(deliveries, "%lu %lu %u\n", end, delay, depth) > 0);
		}
		if (delay > worst[i])
			worst[i] = delay;
		count[i]++;
		if (scenario("slow") || scenario("backpressure"))
			usleep(2000);
		if (scenario("mixed")) {
			for (volatile int j = 0; j < 30000; j++) {}
			usleep(250);
		}
		if (pages && count[i] % 256 == 1) {
			for (size_t j = 0; j < size; j += 4096)
				pages[j] = 1;
		}
	}
	free((void *)pages);
	return NULL;
}

int main(int argc, char **argv)
{
	pthread_t readers[4], workers[4];
	if ((argc != 3 && argc != 4) || atoi(argv[2]) < 1 || atoi(argv[2]) > 120)
		return 2;
	mode = argv[1];
	int nr = scenario("multiple") ? 4 : 1;
	int demo = !strcmp(mode, "demo");
	int nw = demo || !strcmp(mode, "cpu") || !strcmp(mode, "scheduler") ? 4 : 0;
	if (!nw && nr == 1 && !scenario("slow") && !scenario("bursts") &&
	    !scenario("backpressure") && !scenario("mixed") && !scenario("memory"))
		return 2;
	if (nw) {
		cpu_set_t set;
		int cpu = sched_getcpu();
		check(cpu >= 0 && cpu < CPU_SETSIZE);
		CPU_ZERO(&set);
		CPU_SET(cpu, &set);
		check(sched_setaffinity(0, sizeof(set), &set) == 0);
	}
	check(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, channel) == 0);
	if (demo || !strcmp(mode, "backpressure")) {
		int bytes = 4096;
		check(!setsockopt(channel[0], SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes)));
	}
	if (argc == 4) {
		deliveries = fopen(argv[3], "wx");
		check(deliveries != NULL);
	}
	begin = now();
	deadline = begin + (uint64_t)atoi(argv[2]) * 1000000000;
	for (long i = 0; i < nr; i++)
		check(!pthread_create(readers + i, NULL, receive, (void *)i));
	for (int i = 0; i < nw; i++)
		check(!pthread_create(workers + i, NULL, load, NULL));
	uint64_t packet[16] = {};
	unsigned long sent = 0, received = 0, peak = 0;
	while (now() < deadline) {
		if (deliveries)
			__atomic_fetch_add(&outstanding, 1, __ATOMIC_RELAXED);
		packet[0] = now();
		check(send(channel[0], packet, sizeof(packet), 0) == sizeof(packet));
		sent++;
		if (scenario("bursts")) {
			if (!(sent % 128))
				usleep(20000);
		} else if (!scenario("backpressure")) {
			usleep(scenario("slow") ? 1500 : 500);
		}
	}
	shutdown(channel[0], SHUT_WR);
	for (int i = 0; i < nr; i++) {
		check(!pthread_join(readers[i], NULL));
		received += count[i];
		if (peak < worst[i])
			peak = worst[i];
	}
	for (int i = 0; i < nw; i++)
		check(!pthread_join(workers[i], NULL));
	if (deliveries)
		check(!fclose(deliveries) && !outstanding);
	close(channel[0]);
	close(channel[1]);
	printf("{\"scenario\":\"%s\",\"sent\":%lu,\"received\":%lu,\"max_delivery_ns\":%lu}\n",
	       mode, sent, received, peak);
	return sent != received || !sent;
}
