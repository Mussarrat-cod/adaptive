// lat.c - models an interactive task and measures how well the OS serves it.
//
// Loop: sleep ~period_ms, wake up, do work_ms of real CPU work (like handling
// a keystroke or a request), repeat. For every iteration we record
//   wake_lat : how late the task woke up after its timer fired
//   stall    : extra time the whole "wake + work" step took beyond the work
//              itself (time spent waiting behind other tasks)
// and print avg / p50 / p95 / p99 / max for both.
//
// usage: lat [duration_s=20] [period_ms=10] [work_ms=3] [label=run] [csv=-]
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>

static inline uint64_t now_ns(clockid_t c)
{
	struct timespec ts;
	clock_gettime(c, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static int cmp(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

struct stats { double avg, p50, p95, p99, max; };

static struct stats summarize(uint64_t *v, size_t n)
{
	struct stats s = {0};
	double sum = 0;
	size_t i;

	if (!n)
		return s;
	qsort(v, n, sizeof(*v), cmp);
	for (i = 0; i < n; i++)
		sum += v[i];
	s.avg = sum / n / 1000.0;
	s.p50 = v[n * 50 / 100] / 1000.0;
	s.p95 = v[n * 95 / 100] / 1000.0;
	s.p99 = v[n * 99 / 100 >= n ? n - 1 : n * 99 / 100] / 1000.0;
	s.max = v[n - 1] / 1000.0;
	return s;
}

int main(int argc, char **argv)
{
	int duration = argc > 1 ? atoi(argv[1]) : 20;
	int period_ms = argc > 2 ? atoi(argv[2]) : 10;
	int work_ms = argc > 3 ? atoi(argv[3]) : 3;
	const char *label = argc > 4 ? argv[4] : "run";
	const char *csv = argc > 5 ? argv[5] : "-";
	uint64_t period = (uint64_t)period_ms * 1000000ull;
	uint64_t work = (uint64_t)work_ms * 1000000ull;
	size_t cap = (size_t)duration * 1000 / (period_ms ? period_ms : 1) + 1024;
	uint64_t *wake = malloc(cap * sizeof(*wake));
	uint64_t *stall = malloc(cap * sizeof(*stall));
	size_t n = 0;
	uint64_t end, target;
	struct stats w, s;

	if (!wake || !stall)
		return 1;

	end = now_ns(CLOCK_MONOTONIC) + (uint64_t)duration * 1000000000ull;
	target = now_ns(CLOCK_MONOTONIC) + period;

	while (now_ns(CLOCK_MONOTONIC) < end && n < cap) {
		struct timespec ts = { .tv_sec = target / 1000000000ull,
				       .tv_nsec = target % 1000000000ull };
		uint64_t woke, c0, done, total;

		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
		woke = now_ns(CLOCK_MONOTONIC);

		c0 = now_ns(CLOCK_THREAD_CPUTIME_ID);
		while (now_ns(CLOCK_THREAD_CPUTIME_ID) - c0 < work)
			;
		done = now_ns(CLOCK_MONOTONIC);

		wake[n] = woke > target ? woke - target : 0;
		total = done - target;
		stall[n] = total > work ? total - work : 0;
		n++;
		target = done + period;
	}

	w = summarize(wake, n);
	s = summarize(stall, n);

	printf("[%s] samples=%zu (period=%dms, work=%dms)\n", label, n, period_ms, work_ms);
	printf("  wake latency (us): avg=%.0f p50=%.0f p95=%.0f p99=%.0f max=%.0f\n",
	       w.avg, w.p50, w.p95, w.p99, w.max);
	printf("  stall        (us): avg=%.0f p50=%.0f p95=%.0f p99=%.0f max=%.0f\n",
	       s.avg, s.p50, s.p95, s.p99, s.max);

	if (csv[0] && !(csv[0] == '-' && !csv[1])) {
		FILE *f = fopen(csv, "a");
		if (f) {
			fprintf(f, "lat,%s,%zu,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f\n",
				label, n, w.avg, w.p50, w.p95, w.p99, w.max,
				s.avg, s.p50, s.p95, s.p99);
			fclose(f);
		}
	}
	return 0;
}
