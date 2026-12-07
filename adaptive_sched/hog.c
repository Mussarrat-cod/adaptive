// hog.c - spawns N pure CPU hogs (busy loops that never sleep).
//
// usage: hog [count=4] [seconds=0 (run until killed)] [label=-] [csv=-]
// On exit it reports the total CPU time the hogs consumed, so we can show
// that regulating them does not starve them (total hog throughput stays up).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>

static pid_t kids[1024];
static int nkids;

static void stop(int sig)
{
	int i;
	(void)sig;
	for (i = 0; i < nkids; i++)
		kill(kids[i], SIGKILL);
}

int main(int argc, char **argv)
{
	int count = argc > 1 ? atoi(argv[1]) : 4;
	int secs = argc > 2 ? atoi(argv[2]) : 0;
	const char *label = argc > 3 ? argv[3] : "-";
	const char *csv = argc > 4 ? argv[4] : "-";
	struct rusage ru;
	double cpu;
	int i;

	if (count < 1 || count > 1024)
		return 1;

	signal(SIGTERM, stop);
	signal(SIGINT, stop);

	for (i = 0; i < count; i++) {
		pid_t p = fork();
		if (p == 0) {
			volatile unsigned long x = 0;
			prctl(PR_SET_PDEATHSIG, SIGKILL);
			for (;;)
				x++;
		}
		kids[nkids++] = p;
	}

	if (secs > 0) {
		sleep(secs);
		stop(0);
	}
	while (wait(NULL) > 0)
		;

	getrusage(RUSAGE_CHILDREN, &ru);
	cpu = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 +
	      ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;
	printf("[%s] hogs=%d total_hog_cpu_seconds=%.2f\n", label, count, cpu);

	if (csv[0] && !(csv[0] == '-' && !csv[1])) {
		FILE *f = fopen(csv, "a");
		if (f) {
			fprintf(f, "hog,%s,%d,%.2f\n", label, count, cpu);
			fclose(f);
		}
	}
	return 0;
}
