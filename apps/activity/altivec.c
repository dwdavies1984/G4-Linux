/* AltiVec: how hard the G4's vector unit is working, from the processor's own counters.
 * Counting every process (root's too) needs a permission Activity Monitor hasn't, so a
 * small helper does it (g4-activity-altivec, which has CAP_PERFMON and gives it up once
 * its counters are open). It runs only while the window is on screen: closed, hidden or
 * in the Dock, nothing counts.
 *
 * At each sample it is asked for the counts since the last: AltiVec instructions (those
 * its four units completed), all instructions and cycles, and which processes ran the
 * AltiVec ones (a sample every million of them). From them:
 *   sys.altivec    the share of the processor's work that was AltiVec: how busy the
 *                  processor was, times the share of its instructions that were AltiVec
 *                  (0-100, of every processor, as the CPU load is)
 *   p->altivec     the same for one process, in % of one processor, as % CPU is: the
 *                  processes' add up to the whole.
 * Without its capability the helper counts only the person's own processes, each with its
 * own instructions: a process's share is then its % CPU times the share of its
 * instructions that were AltiVec, and the whole is theirs added up (sys.altivec_own). */
#include "activity.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef ACT_ALTIVEC
#define ACT_ALTIVEC "/usr/libexec/g4linux/g4-activity-altivec"
#endif

static GPid child;
static int to = -1, from = -1;
static guint watch;
static gboolean given_up;
static gint64 asked_at;
static GString *in;

static void close_pipes(void)
{
	if (to >= 0)
		close(to);
	if (from >= 0)
		close(from);
	to = from = -1;
}

/* Why there are no counters, if it said so ("no REASON"): not asked again. */
static void heard_no(void)
{
	if (!in || !g_str_has_prefix(in->str, "no "))
		return;
	g_autofree char *why = g_strndup(in->str + 3, strcspn(in->str + 3, "\n"));
	g_strlcpy(sys.altivec_why, why, sizeof sys.altivec_why);
	given_up = TRUE;
	sys.have_altivec = FALSE;
}

static void on_helper_exit(GPid pid, int status, gpointer u)
{
	(void)status;
	(void)u;
	g_spawn_close_pid(pid);
	if (pid == child) {
		/* Gone by itself: what it said on the way (it says why at once, then goes). */
		char buf[256];
		ssize_t n = from >= 0 ? read(from, buf, sizeof buf - 1) : -1;
		if (n > 0 && in) {
			g_string_truncate(in, 0);
			g_string_append_len(in, buf, n);
			heard_no();
		}
		child = 0;
		watch = 0;
		close_pipes();
	}
}

void altivec_start(void)
{
	if (child || given_up)
		return;
	const char *helper = g_getenv("G4_ACTIVITY_ALTIVEC_HELPER");      /* (tests: a stand-in) */
	char *argv[] = {(char *)(helper && *helper ? helper : ACT_ALTIVEC), NULL};
	GError *e = NULL;
	if (!g_spawn_async_with_pipes(NULL, argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
				      &child, &to, &from, NULL, &e)) {
		g_clear_error(&e);
		g_strlcpy(sys.altivec_why, "Its helper isn't installed", sizeof sys.altivec_why);
		given_up = TRUE;
		child = 0;
		return;
	}
	signal(SIGPIPE, SIG_IGN);
	watch = g_child_watch_add(child, on_helper_exit, NULL);
	asked_at = g_get_monotonic_time();
	if (!in)
		in = g_string_new("");
}

void altivec_stop(void)
{
	if (!child)
		return;
	close_pipes();          /* (end of input: it closes its counters and exits) */
	child = 0;              /* (the watch still reaps it) */
	sys.altivec = 0;
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, procs_table());
	while (g_hash_table_iter_next(&it, &k, &v))
		((Proc *)v)->altivec = 0;
}

/* Its answer: up to the line ".", or a "no REASON"; FALSE if none came in time. */
static gboolean answer(int timeout_ms)
{
	g_string_truncate(in, 0);
	gint64 end = g_get_monotonic_time() + timeout_ms * 1000;
	for (;;) {
		if (g_str_has_suffix(in->str, "\n.\n") || !strcmp(in->str, ".\n") ||
		    (g_str_has_prefix(in->str, "no ") && strchr(in->str, '\n')))
			return TRUE;
		int left = (int)((end - g_get_monotonic_time()) / 1000);
		if (left <= 0)
			return FALSE;
		struct pollfd p = {from, POLLIN, 0};
		if (poll(&p, 1, left) <= 0)
			continue;
		char buf[4096];
		ssize_t n = read(from, buf, sizeof buf);
		if (n <= 0)
			return in->len > 0 && g_str_has_prefix(in->str, "no ");
		g_string_append_len(in, buf, n);
		if (in->len > 1 << 20)
			return FALSE;
	}
}

void altivec_sample(void)
{
	if (!child || to < 0)
		return;
	gint64 now = g_get_monotonic_time();
	double dt = (now - asked_at) / 1e6;
	asked_at = now;
	gboolean sent = write(to, "\n", 1) == 1;      /* (it may have said "no" and gone already) */
	gboolean got = answer(sent ? 500 : 100);
	if (got)
		heard_no();
	if (!got || !sent || given_up) {
		altivec_stop();
		return;
	}
	unsigned long long cycles = 0, insns = 0, vec = 0;
	unsigned permille = 1000;
	char mode[8] = "";
	if (sscanf(in->str, "ok %llu %llu %llu %u %7s", &cycles, &insns, &vec, &permille, mode) < 4)
		return;
	sys.have_altivec = TRUE;
	sys.altivec_own = !strcmp(mode, "own");
	double busy = sys.user + sys.system;            /* % of every processor */
	double share = insns ? (double)vec / insns : 0;
	sys.altivec_share = share * 100;
	sys.altivec_rate = dt > 0 ? vec / dt : 0;       /* (the helper has scaled the counts) */
	/* Each process: its share of the AltiVec instructions, as a share of the processor. */
	GHashTable *t = procs_table();
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, t);
	while (g_hash_table_iter_next(&it, &k, &v))
		((Proc *)v)->altivec = 0;
	double per = insns ? busy * sys.cpus / (double)insns : 0;      /* (% of one processor) */
	double mine = 0;
	for (const char *l = strchr(in->str, '\n'); l && l[1]; l = strchr(l + 1, '\n')) {
		int pid;
		unsigned long long n, n_insns = 0;
		int got = sscanf(l + 1, "p %d %llu %llu", &pid, &n, &n_insns);
		if (got < 2 || pid <= 0)
			continue;
		Proc *p = g_hash_table_lookup(t, GINT_TO_POINTER(pid));
		if (!p)
			continue;
		if (sys.altivec_own)
			/* (its own instructions are known: its share of them, of its processor time) */
			p->altivec = got == 3 && n_insns ? MIN(p->cpu * n / n_insns, p->cpu) : 0;
		else
			p->altivec = MIN(n * per, 100.0 * sys.cpus);
		mine += p->altivec;
	}
	/* The whole: every process's AltiVec as a share of the processor; or, own processes
	 * only, theirs added up. */
	sys.altivec = CLAMP(sys.altivec_own ? mine / sys.cpus : busy * share, 0, 100);
}
