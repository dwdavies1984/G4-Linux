/* g4-activity-altivec: how hard AltiVec is working, for Activity Monitor, from the G4's own
 * performance counters (perf events; Linux's arch/powerpc/perf/mpc7450-pmu.c).
 *
 * AltiVec's instructions are those its four units complete, each counted on its own; on
 * the 7450 family (MPC7450 events 8-11, which only PMC1, PMC2 and PMC4 can count; the 7400
 * and 7410's are in FAMILIES):
 *   0x008  VPU, permute            0x009  VFPU, floating point
 *   0x00a  VIU1, simple integer    0x00b  VIU2, complex integer
 * (Its loads and stores are the load/store unit's, and not among them. PMC3's event 10,
 * "dispatches to the VR issue queue", isn't a count of instructions: on a G4 it counted
 * 16 for a loop turn of five AltiVec instructions, four for every cycle the queue was
 * busy.) Beside them: instructions completed (0x002, PMC1-4, so PMC3) and cycles (0x001,
 * any). Four unit events for three counters: the kernel turns them about, three at a
 * time, and each count is scaled by the share of the time it ran.
 *
 * Every process (root's too): counted on each processor, instructions and cycles always
 * on (pinned), and each unit event sampled every 1,000,000 instructions for which process
 * ran them (at most a few hundred interrupts a second, when AltiVec is flat out). That
 * needs CAP_PERFMON (perf_event_paranoid stays 2): a file capability the package gives
 * this program. It opens its counters, then gives up every capability (and root, were it
 * ever run as root or set-user-ID) before it reads a byte; it isn't dumpable, so no one
 * can take them from it.
 *
 * Without the capability (a filesystem that couldn't keep it), only the person's own
 * processes: each of their threads counted on its own, user space only, as any program may
 * count its own; a new thread from the next answer on.
 *
 * After that it only answers its parent: each line on standard input asks for the counts
 * since the last answer:
 *
 *   ok CYCLES INSTRUCTIONS VECTOR PERMILLE [own]   (PERMILLE: the least share of the time a
 *   p PID VECTOR [INSTRUCTIONS]                     unit's count ran, for the scaling; "own"
 *   ...                                             and a process's instructions: its own
 *   .                                               processes only)
 *
 * It says "no REASON" and exits 1 if there are no counters: a processor whose events it
 * doesn't know, or one Linux can't count on (the 7400 and 7410: see FAMILIES). End of
 * input ends it, and its counters with it: while Activity Monitor's window is closed,
 * nothing counts.
 *
 *   g4-activity-altivec --once SECONDS     count for SECONDS and print one answer (tests)
 *   g4-activity-altivec --events           which family this processor is, and its events
 *   G4_ALTIVEC_TEST=software               (tests on a PC, unprivileged only: every event the
 *                                           kernel's task clock, any processor; =nopmu: as if
 *                                           Linux had no counters)
 *   G4_ALTIVEC_TEST_PVR=800c               (tests, unprivileged only: as if this PVR's)
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/perf_event.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define MAX_CPUS 8
#define RING_PAGES 8            /* 32 KB a unit a processor: some 1300 samples */
#define PERIOD 1000000
#define MAX_PIDS 1024
#define MAX_THREADS 768         /* (own processes: five counters a thread) */

enum { VPU, VFPU, VIU1, VIU2, N_UNITS, INSNS = N_UNITS, CYCLES, N_EV };

/* Each G4 family's events, by its PVR's version (/proc/cpuinfo's "(pvr VVVV RRRR)"): the
 * units' (permute, float, simple integer, complex integer), instructions completed, cycles. */
enum { FAMILY_NONE, FAMILY_7450, FAMILY_7400 };
static const struct {
	const char *name;
	uint64_t config[N_EV];
	int pin;                        /* instructions and cycles have counters of their own */
	const char *no_driver;          /* what's said when Linux has no counters for it */
} FAMILIES[] = {
	[FAMILY_NONE] = {"none", {0}, 0, NULL},
	/* 7450, 7455, 7447/7457, 7447A, 7448: events 8-11 on PMC1, 2 or 4; six counters. */
	[FAMILY_7450] = {"7450", {0x008, 0x009, 0x00a, 0x00b, 0x002, 0x001}, 1,
			 "Linux's counters for its processor aren't there"},
	/* 7400 and 7410 (MPC7400 user's manual; Shark's 7400 tables): each unit's on its own
	 * counter, event 7 of each: PMC1 VPU, PMC4 VFPU, PMC2 VSIU (simple), PMC3 VCIU
	 * (complex), written as Linux writes a counter's own event, (PMC << 8) | event. Four
	 * counters, all the units': instructions and cycles take turns with them. Linux has
	 * no counter driver for this family (arch/powerpc/perf has the 7450's only), so these
	 * count nothing until it has one: a Titanium PowerBook, an early Power Mac G4 or the
	 * Cube would test them. */
	[FAMILY_7400] = {"7400", {0x107, 0x407, 0x207, 0x307, 0x002, 0x001}, 0,
			 "Linux has no counter driver for its processor, a 7400 or 7410, yet"},
};
static int family;
static unsigned pvr;            /* its version, 0 if not known */
static int software;            /* G4_ALTIVEC_TEST=software */
static int no_pmu;              /* G4_ALTIVEC_TEST=nopmu: as if Linux had no counters (tests) */

typedef struct {
	uint64_t value, enabled, running;
} Count;

typedef struct {
	int fd[N_EV];
	struct perf_event_mmap_page *ring[N_UNITS];
	Count last[N_EV];
} Cpu;

static Cpu cpus[MAX_CPUS];
static int n_cpus;
static long page_size;
static size_t ring_size;        /* each ring's data part */
static int own;                 /* only the person's own processes */

typedef struct {
	int tid, pid, seen;
	int fd[N_UNITS + 1];            /* the units, and instructions; -1: can't be counted */
	Count last[N_UNITS + 1];
} Thread;

static Thread threads[MAX_THREADS];
static int n_threads, scan_no;

static struct {
	int pid;
	double vec, insns;              /* (every process: its samples' periods, scaled as the counts) */
} pids[MAX_PIDS];
static int n_pids;

static int open_event(int which, int pid, int cpu, int sample)
{
	struct perf_event_attr a;
	memset(&a, 0, sizeof a);
	a.size = sizeof a;
	if (no_pmu) {
		errno = ENOENT;
		return -1;
	}
	a.type = software ? PERF_TYPE_SOFTWARE : PERF_TYPE_RAW;
	a.config = software ? PERF_COUNT_SW_TASK_CLOCK : FAMILIES[family].config[which];
	a.exclude_hv = 1;
	a.exclude_kernel = pid >= 0;    /* (a process's own: what anyone may count of theirs) */
	a.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
	if (sample) {
		a.sample_period = PERIOD;
		a.sample_type = PERF_SAMPLE_TID | PERF_SAMPLE_PERIOD;
		a.wakeup_events = 1u << 30;     /* (never woken: the rings are read when asked) */
	}
	/* (Always counting where they have counters of their own: the units take turns around them.) */
	a.pinned = pid < 0 && which >= N_UNITS && FAMILIES[family].pin;
	return (int)syscall(SYS_perf_event_open, &a, pid, cpu, -1, PERF_FLAG_FD_CLOEXEC);
}

/* The processor's PVR version, from /proc/cpuinfo's "revision : 1.2 (pvr 8002 0102)". */
static unsigned read_pvr(void)
{
	char buf[4096];
	FILE *f = fopen("/proc/cpuinfo", "r");
	if (!f)
		return 0;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	const char *p = strstr(buf, "(pvr ");
	return p ? (unsigned)strtoul(p + 5, NULL, 16) : 0;
}

static int family_of(unsigned version)
{
	switch (version) {
	case 0x8000:            /* 7450 */
	case 0x8001:            /* 7455 */
	case 0x8002:            /* 7447, 7457 */
	case 0x8003:            /* 7447A */
	case 0x8004:            /* 7448 */
		return FAMILY_7450;
	case 0x000c:            /* 7400 */
	case 0x800c:            /* 7410 */
		return FAMILY_7400;
	}
	return FAMILY_NONE;
}

static void close_all(void)
{
	for (int c = 0; c < MAX_CPUS; c++)
		for (int e = 0; e < N_EV; e++)
			if (cpus[c].fd[e] > 0) {
				close(cpus[c].fd[e]);
				cpus[c].fd[e] = -1;
			}
}

/* Every processor's counters; or, without the permission for that, none yet (own). */
static const char *open_all(void)
{
	if (!software && family == FAMILY_NONE)
		return "its processor isn't a G4 whose counters this knows";
	long n = sysconf(_SC_NPROCESSORS_ONLN);
	n_cpus = n < 1 ? 1 : n > MAX_CPUS ? MAX_CPUS : (int)n;
	page_size = sysconf(_SC_PAGESIZE);
	ring_size = (size_t)RING_PAGES * page_size;
	for (int c = 0; c < n_cpus; c++) {
		Cpu *k = &cpus[c];
		/* (The pinned two first: they must have their counters.) */
		for (int e = N_EV - 1; e >= 0; e--) {
			k->fd[e] = open_event(e, -1, c, e < N_UNITS);
			if (k->fd[e] < 0) {
				if (errno == EACCES || errno == EPERM) {
					close_all();
					own = 1;
					return NULL;
				}
				return errno == ENOENT || errno == EOPNOTSUPP || errno == ENODEV ? FAMILIES[family].no_driver
				       : strerror(errno);
			}
			if (e < N_UNITS) {
				void *m = mmap(NULL, ring_size + page_size, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd[e], 0);
				if (m == MAP_FAILED)
					return "the sample ring couldn't be mapped";
				k->ring[e] = m;
			}
		}
	}
	return NULL;
}

/* Every capability given up (and root, if it ever had it): the counters are open, and
 * nothing more is wanted. Not dumpable, so no one can take them. */
static int drop_privileges(void)
{
	prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
	if (setresgid(getgid(), getgid(), getgid()) || setresuid(getuid(), getuid(), getuid()))
		return -1;
	struct __user_cap_header_struct h = {_LINUX_CAPABILITY_VERSION_3, 0};
	struct __user_cap_data_struct d[2];
	memset(d, 0, sizeof d);
	if (syscall(SYS_capset, &h, d))
		return -1;
	prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
	return 0;
}

static int pid_slot(int pid)
{
	for (int i = 0; i < n_pids; i++)
		if (pids[i].pid == pid)
			return i;
	if (n_pids == MAX_PIDS)
		return -1;
	pids[n_pids].pid = pid;
	pids[n_pids].vec = pids[n_pids].insns = 0;
	return n_pids++;
}

/* A unit's samples since the last look: which process each was, and its period (times
 * SCALE, as the unit's count). */
static void drain(struct perf_event_mmap_page *mp, double scale)
{
	uint64_t head = __atomic_load_n(&mp->data_head, __ATOMIC_ACQUIRE), tail = mp->data_tail;
	const unsigned char *data = (const unsigned char *)mp + page_size;
	while (tail + sizeof(struct perf_event_header) <= head) {
		struct perf_event_header h;
		unsigned char rec[64];
		size_t off = tail % ring_size;
		for (size_t i = 0; i < sizeof h; i++)
			((unsigned char *)&h)[i] = data[(off + i) % ring_size];
		if (h.size < sizeof h || tail + h.size > head)
			break;
		if (h.type == PERF_RECORD_SAMPLE && h.size >= sizeof h + 16 && h.size <= sizeof rec) {
			for (size_t i = 0; i < h.size; i++)
				rec[i] = data[(off + i) % ring_size];
			uint32_t pid;
			uint64_t period;
			memcpy(&pid, rec + sizeof h, 4);
			memcpy(&period, rec + sizeof h + 8, 8);
			int s = pid_slot((int)pid);
			if (s >= 0)
				pids[s].vec += period * scale;
		}
		tail += h.size;
	}
	__atomic_store_n(&mp->data_tail, tail, __ATOMIC_RELEASE);
}

/* A counter's count since LAST, scaled up for the time it didn't run; and the share of
 * the time it did (for its samples, which miss that time too). */
static double since(int fd, Count *last, double *ran)
{
	Count v;
	*ran = 1;
	if (fd < 0 || read(fd, &v, sizeof v) != (ssize_t)sizeof v)
		return 0;
	uint64_t dv = v.value - last->value, de = v.enabled - last->enabled, dr = v.running - last->running;
	*last = v;
	if (!dr)
		return *ran = 0;
	*ran = de ? (double)dr / de : 1;
	return dv / *ran;
}

/* ---- Own processes only: their threads, each counted ---- */

static void thread_close(Thread *t)
{
	for (int e = 0; e <= N_UNITS; e++)
		if (t->fd[e] >= 0)
			close(t->fd[e]);
}

/* What a thread counted since the last answer, added to its process's. */
static void thread_read(Thread *t, double *least)
{
	if (t->fd[0] < 0)
		return;
	int s = pid_slot(t->pid);
	for (int e = 0; e <= N_UNITS; e++) {
		double ran, v = since(t->fd[e], &t->last[e], &ran);
		if (s >= 0)
			*(e < N_UNITS ? &pids[s].vec : &pids[s].insns) += v;
		if (e < N_UNITS && ran > 0 && ran < *least)
			*least = ran;
	}
}

static int max_threads = MAX_THREADS;  /* (and five counters each within the file limit) */

static void thread_add(int pid, int tid)
{
	if (n_threads >= max_threads)
		return;
	Thread *t = &threads[n_threads++];
	memset(t, 0, sizeof *t);
	t->pid = pid;
	t->tid = tid;
	t->seen = scan_no;
	for (int e = 0; e <= N_UNITS; e++)
		t->fd[e] = -1;
	for (int e = 0; e <= N_UNITS; e++)
		if ((t->fd[e] = open_event(e, tid, -1, 0)) < 0) {
			thread_close(t);            /* (not countable: kept, so as not to try again) */
			for (int i = 0; i <= N_UNITS; i++)
				t->fd[i] = -1;
			return;
		}
}

/* The person's processes' threads now: new ones counted from here on; those gone read
 * a last time and forgotten. */
static void scan(double *least)
{
	scan_no++;
	uid_t me = getuid();
	DIR *d = opendir("/proc");
	for (struct dirent *e; d && (e = readdir(d));) {
		if (e->d_name[0] < '1' || e->d_name[0] > '9')
			continue;
		struct stat st;
		if (fstatat(dirfd(d), e->d_name, &st, 0) || st.st_uid != me)
			continue;
		int pid = atoi(e->d_name);
		char path[64];
		snprintf(path, sizeof path, "/proc/%d/task", pid);
		DIR *td = opendir(path);
		for (struct dirent *te; td && (te = readdir(td));) {
			if (te->d_name[0] < '1' || te->d_name[0] > '9')
				continue;
			int tid = atoi(te->d_name), i;
			for (i = 0; i < n_threads && threads[i].tid != tid; i++)
				;
			if (i < n_threads)
				threads[i].seen = scan_no;
			else
				thread_add(pid, tid);
		}
		if (td)
			closedir(td);
	}
	if (d)
		closedir(d);
	for (int i = 0; i < n_threads;) {
		if (threads[i].seen == scan_no) {
			i++;
			continue;
		}
		thread_read(&threads[i], least);      /* (gone: what it did before it went) */
		thread_close(&threads[i]);
		threads[i] = threads[--n_threads];
	}
}

static void answer(void)
{
	double insns = 0, cycles = 0, vec = 0, least = 1;
	n_pids = 0;
	if (own) {
		for (int i = 0; i < n_threads; i++)
			thread_read(&threads[i], &least);
		scan(&least);
		for (int i = 0; i < n_pids; i++) {
			vec += pids[i].vec;
			insns += pids[i].insns;
		}
	}
	for (int c = 0; !own && c < n_cpus; c++) {
		Cpu *k = &cpus[c];
		double ran;
		insns += since(k->fd[INSNS], &k->last[INSNS], &ran);
		cycles += since(k->fd[CYCLES], &k->last[CYCLES], &ran);
		for (int u = 0; u < N_UNITS; u++) {
			vec += since(k->fd[u], &k->last[u], &ran);
			least = ran < least ? ran : least;
			drain(k->ring[u], ran > 0 ? 1 / ran : 0);
		}
	}
	printf("ok %.0f %.0f %.0f %u%s\n", cycles, insns, vec, (unsigned)(least * 1000 + .5), own ? " own" : "");
	for (int i = 0; i < n_pids; i++) {
		if (pids[i].vec < 1)
			continue;
		if (own)
			printf("p %d %.0f %.0f\n", pids[i].pid, pids[i].vec, pids[i].insns);
		else
			printf("p %d %.0f\n", pids[i].pid, pids[i].vec);
	}
	printf(".\n");
	fflush(stdout);
}

int main(int argc, char **argv)
{
	int once = 0, events = 0;
	if (argc == 3 && !strcmp(argv[1], "--once"))
		once = atoi(argv[2]);
	else if (argc == 2 && !strcmp(argv[1], "--events"))
		events = 1;
	else if (argc != 1) {
		fprintf(stderr, "usage: g4-activity-altivec [--once SECONDS | --events]\n");
		return 2;
	}
	/* (secure_getenv: never for a program that was given a privilege) */
	const char *test = secure_getenv("G4_ALTIVEC_TEST");
	software = test && !strcmp(test, "software");
	no_pmu = test && !strcmp(test, "nopmu");
	const char *forced = secure_getenv("G4_ALTIVEC_TEST_PVR");     /* (tests: "800c", a 7410) */
	pvr = forced ? (unsigned)strtoul(forced, NULL, 16) : read_pvr();
	family = family_of(pvr);
	if (events) {
		printf("pvr %04x: %s", pvr, FAMILIES[family].name);
		for (int e = 0; family != FAMILY_NONE && e < N_EV; e++)
			printf(" %s=0x%03llx", (const char *[]){"vpu", "vfpu", "viu1", "viu2", "insns", "cycles"}[e],
			       (unsigned long long)FAMILIES[family].config[e]);
		printf("%s\n", family == FAMILY_NONE ? "" : FAMILIES[family].pin ? " (insns, cycles pinned)" : " (all take turns)");
		return 0;
	}
	for (int c = 0; c < MAX_CPUS; c++)
		for (int e = 0; e < N_EV; e++)
			cpus[c].fd[e] = -1;
	const char *why = open_all();
	if (drop_privileges()) {
		printf("no its privileges couldn't be given up\n");
		return 1;
	}
	if (why) {
		printf("no %s\n", why);
		fflush(stdout);
		return 1;
	}
	if (own) {
		/* Five counters a thread: room for them. */
		struct rlimit r;
		if (!getrlimit(RLIMIT_NOFILE, &r)) {
			if (r.rlim_cur < r.rlim_max) {
				r.rlim_cur = r.rlim_max;
				setrlimit(RLIMIT_NOFILE, &r);
				getrlimit(RLIMIT_NOFILE, &r);
			}
			if (r.rlim_cur != RLIM_INFINITY && (r.rlim_cur - 32) / (N_UNITS + 1) < (rlim_t)max_threads)
				max_threads = r.rlim_cur > 32 ? (int)((r.rlim_cur - 32) / (N_UNITS + 1)) : 0;
		}
		double least = 1;
		scan(&least);
	}
	if (once > 0) {
		answer();               /* (from here) */
		sleep((unsigned)once);
		answer();
		return 0;
	}
	char line[64];
	while (fgets(line, sizeof line, stdin))
		answer();
	return 0;
}
