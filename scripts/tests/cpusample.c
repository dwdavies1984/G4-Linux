/* SPDX-License-Identifier: GPL-2.0-or-later */
/* cpusample: where the processor goes, a few milliseconds at a time, for programs by
 * name (their /proc/PID/comm). For finding what stalls the desktop for a moment, as
 * when a window opens:
 *
 *   cpusample MILLISECONDS STEP_MS NAME...      e.g. cpusample 4000 10 X g4-wm g4-compositor xterm
 *
 * Every STEP_MS, the time each NAME ran since the last step (from schedstat, in
 * nanoseconds), summed over all processes of that name; a line for each step in which
 * any ran more than half a millisecond, then the totals. Times are from its start
 * (which it gives as the compositor's trace does: CLOCK_MONOTONIC, seconds mod 1000).
 * (Where the kernel keeps no schedstat, from stat: whole ticks, 10 ms or so.)
 * Two names are not programs: +all, every process (the processor's busy time, from
 * /proc/stat), and +io, the time it sat idle waiting for the disk. At the end, the
 * processes that ran most over the whole time, whatever their names (kernel threads
 * too), and its own share. Light: the processes are found once (and again every
 * quarter second, for ones that start), not looked for in all of /proc at each step. */
#define _GNU_SOURCE
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAXN 8

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* A process's run time in ns: from schedstat where the kernel keeps it, else from stat
 * (user and system time, in ticks). */
static unsigned long long run_ns(const char *pid)
{
	char path[300], buf[1024];
	unsigned long long ns = 0;
	snprintf(path, sizeof path, "/proc/%s/schedstat", pid);
	FILE *f = fopen(path, "r");
	if (f) {
		int ok = fscanf(f, "%llu", &ns) == 1;
		fclose(f);
		if (ok)
			return ns;
	}
	snprintf(path, sizeof path, "/proc/%s/stat", pid);
	if (!(f = fopen(path, "r")))
		return 0;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	char *p = strrchr(buf, ')');
	unsigned long long ut = 0, st = 0;
	if (p && sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) == 2)
		ns = (ut + st) * (1000000000ull / sysconf(_SC_CLK_TCK));
	return ns;
}

/* The processor's busy time (all of it) or time waiting for the disk, in ns. */
static unsigned long long system_ns(int io)
{
	unsigned long long v[8] = {0};
	FILE *f = fopen("/proc/stat", "r");
	if (!f)
		return 0;
	int got = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7);
	fclose(f);
	if (got < 7)
		return 0;
	unsigned long long ticks = io ? v[4] : v[0] + v[1] + v[2] + v[5] + v[6] + v[7];
	return ticks * (1000000000ull / sysconf(_SC_CLK_TCK));
}

/* The processes called each name, found in /proc, and each one's run time when last
 * read. (One found later than the start started since: all its time is new.) */
#define MAXP 64
static int pids[MAXP], pid_name[MAXP], npids;
static unsigned long long pid_last[MAXP];

static void comm_of(const char *pid, char *comm, size_t n)
{
	char path[300];
	comm[0] = 0;
	snprintf(path, sizeof path, "/proc/%s/comm", pid);
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	if (fgets(comm, (int)n, f))
		comm[strcspn(comm, "\n")] = 0;
	fclose(f);
}

static unsigned long long pid_ns(int pid)
{
	char s[16];
	snprintf(s, sizeof s, "%d", pid);
	return run_ns(s);
}

static void find_pids(char **names, int n, int first)
{
	int old[MAXP], nold = npids;
	unsigned long long old_last[MAXP];
	memcpy(old, pids, sizeof old);
	memcpy(old_last, pid_last, sizeof old_last);
	npids = 0;
	DIR *d = opendir("/proc");
	struct dirent *e;
	while (d && (e = readdir(d)) && npids < MAXP) {
		if (e->d_name[0] < '0' || e->d_name[0] > '9')
			continue;
		char comm[64];
		comm_of(e->d_name, comm, sizeof comm);
		for (int i = 0; i < n; i++)
			if (names[i][0] != '+' && !strcmp(comm, names[i])) {
				int pid = atoi(e->d_name), k = npids++;
				pids[k] = pid;
				pid_name[k] = i;
				pid_last[k] = first ? pid_ns(pid) : 0;
				for (int j = 0; j < nold; j++)
					if (old[j] == pid) pid_last[k] = old_last[j];
			}
	}
	if (d)
		closedir(d);
}

/* Each name's run time since the last step, in ns. */
static void step(char **names, int n, unsigned long long *sys_last, unsigned long long *out)
{
	memset(out, 0, sizeof *out * n);
	for (int i = 0; i < n; i++)
		if (names[i][0] == '+') {
			unsigned long long v = system_ns(!strcmp(names[i], "+io"));
			out[i] = v >= sys_last[i] ? v - sys_last[i] : 0;
			sys_last[i] = v;
		}
	for (int k = 0; k < npids; k++) {
		unsigned long long v = pid_ns(pids[k]);
		if (v >= pid_last[k]) out[pid_name[k]] += v - pid_last[k];
		if (v) pid_last[k] = v;
	}
}

/* Every process's run time, for the ones that ran most. */
#define MAXALL 2048
typedef struct { int pid; unsigned long long ns; char comm[32]; } Proc;
static int all_procs(Proc *p)
{
	int n = 0;
	DIR *d = opendir("/proc");
	struct dirent *e;
	while (d && (e = readdir(d)) && n < MAXALL) {
		if (e->d_name[0] < '0' || e->d_name[0] > '9')
			continue;
		p[n].pid = atoi(e->d_name);
		p[n].ns = run_ns(e->d_name);
		comm_of(e->d_name, p[n].comm, sizeof p[n].comm);
		n++;
	}
	if (d)
		closedir(d);
	return n;
}

static int by_ns(const void *a, const void *b)
{
	unsigned long long x = ((const Proc *)a)->ns, y = ((const Proc *)b)->ns;
	return x < y ? 1 : x > y ? -1 : 0;
}

int main(int argc, char **argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: cpusample MILLISECONDS STEP_MS NAME...\n");
		return 2;
	}
	double dur = atof(argv[1]) / 1000, step_s = atof(argv[2]) / 1000;
	int n = argc - 3 > MAXN ? MAXN : argc - 3;
	char **names = argv + 3;
	unsigned long long sys_last[MAXN] = {0}, cur[MAXN], total[MAXN] = {0};
	static Proc before[MAXALL], after[MAXALL];
	int nbefore = all_procs(before);
	find_pids(names, n, 1);
	step(names, n, sys_last, cur);
	unsigned long long self0 = run_ns("self");
	double t0 = now(), next = t0, found_at = t0;
	{
		struct timespec m;
		clock_gettime(CLOCK_MONOTONIC, &m);
		printf("started at %.3f\n", m.tv_sec % 1000 + m.tv_nsec / 1e9);
	}
	printf("  ms  ");
	for (int i = 0; i < n; i++)
		printf(" %13s", names[i]);
	printf("\n");
	while (now() - t0 < dur) {
		next += step_s;
		double wait = next - now();
		if (wait > 0) {
			struct timespec ts = {(time_t)wait, (long)((wait - (time_t)wait) * 1e9)};
			nanosleep(&ts, NULL);
		}
		if (now() - found_at > 0.25) {
			find_pids(names, n, 0);
			found_at = now();
		}
		step(names, n, sys_last, cur);
		int busy = 0;
		for (int i = 0; i < n; i++) {
			total[i] += cur[i];
			if (cur[i] > 500000)
				busy = 1;
		}
		if (busy) {
			printf("%5.0f ", (now() - t0) * 1000);
			for (int i = 0; i < n; i++)
				printf(" %13.1f", cur[i] / 1e6);
			printf("\n");
		}
	}
	printf("total ");
	for (int i = 0; i < n; i++)
		printf(" %13.1f", total[i] / 1e6);
	printf("\n");
	/* Who ran most, all told (and this, measuring). */
	unsigned long long self = run_ns("self") - self0;
	int nafter = all_procs(after);
	for (int i = 0; i < nafter; i++) {
		unsigned long long was = 0;
		for (int j = 0; j < nbefore; j++)
			if (before[j].pid == after[i].pid) { was = before[j].ns; break; }
		after[i].ns = after[i].ns >= was ? after[i].ns - was : 0;
	}
	qsort(after, nafter, sizeof *after, by_ns);
	printf("most, all told:");
	for (int i = 0; i < nafter && i < 10 && after[i].ns; i++)
		printf(" %s(%d) %.0f;", after[i].comm, after[i].pid, after[i].ns / 1e6);
	printf("\nthis sampler: %.0f ms\n", self / 1e6);
	return 0;
}
