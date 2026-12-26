/* Wait for attachment before exec, preserving the selected PID. */
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (argc < 2 || raise(SIGSTOP))
		return 1;
	execv(argv[1], argv + 1);
	perror("exec workload");
	return 1;
}
