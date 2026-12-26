/* Exercise the real maps independently of the team's unfinished interval reader. */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include "../observer/observer.h"
#include "observer.skel.h"

static void interrupt(int sig) { (void)sig; }

static void *worker(void *unused)
{
	(void)unused;
	for (int i = 0; i < 100; i++)
		close(-1);
	usleep(20000);
	return NULL;
}

int main(void)
{
	struct stat ns;
	int fd[2], status, n = libbpf_num_possible_cpus();
	struct syscall_stats *rows = calloc(n, sizeof(*rows));
	struct observer_bpf *obj = observer_bpf__open();
	unsigned key = 0;
	__u64 next, errors = 0, missing = 0, slow = 0;

	assert(obj && rows && n > 0 && !stat("/proc/self/ns/pid", &ns));
	assert(!pipe(fd));
	pid_t child = fork();
	assert(child >= 0);
	if (!child) {
		struct sigaction act = {.sa_handler = interrupt};
		char c;
		pthread_t thread;

		alarm(10);
		sigaction(SIGUSR1, &act, NULL);
		assert(read(fd[0], &c, 1) == -1 && errno == EINTR);
		assert(!pthread_create(&thread, NULL, worker, NULL));
		worker(NULL);
		pthread_join(thread, NULL);
		_exit(0);
	}
	obj->rodata->target_tgid = child;
	obj->rodata->ns_dev = ns.st_dev;
	obj->rodata->ns_ino = ns.st_ino;
	usleep(50000);
	assert(!observer_bpf__load(obj) && !observer_bpf__attach(obj));
	kill(child, SIGUSR1);
	assert(waitpid(child, &status, 0) == child && status == 0);
	usleep(50000);
	assert(!bpf_map_lookup_elem(bpf_map__fd(obj->maps.stats), &key, rows));
	for (int i = 0; i < n; i++) {
		errors += rows[i].errors;
		missing += rows[i].unmatched_exits;
		slow += rows[i].duration_hist[4];
		assert(!rows[i].start_failures);
	}
	printf("errors=%llu unmatched=%llu slow=%llu\n", errors, missing, slow);
	assert(errors >= 201 && missing && slow >= 2);
	assert(bpf_map_get_next_key(bpf_map__fd(obj->maps.syscall_start), NULL, &next) < 0
	       && errno == ENOENT);
	observer_bpf__destroy(obj);
	free(rows);
}
