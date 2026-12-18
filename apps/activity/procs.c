/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The processes, from /proc.
 *
 * Every sample reads, for each process, /proc/PID/stat (its state, threads, processor
 * time and start), /proc/PID/statm (its memory), and /proc/PID/io (its disk reads and
 * writes) if it is this person's. Each is a small file read straight into one buffer,
 * through a handle on /proc kept open, so a sample costs a few system calls a process.
 * What doesn't change (its name, user and icon) is worked out once, when it is first
 * seen; a process is known by its PID and start time, so a PID used again is a new one.
 * The kernel's own threads are noted once and then only looked at now and then. */
#include "activity.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define KTHREAD_FLAG 0x00200000UL       /* PF_KTHREAD */

ProcTotals proc_totals;
long proc_hz = 100;
int act_needs = NEED_ALL;
void (*procs_gone)(Proc *p);

static int procfd = -1;
static long page_size = 4096;
static int ncpus = 1;
static char buf[4096];
static GHashTable *procs;               /* pid -> Proc */
static GHashTable *users;               /* uid -> name */
static GHashTable *apps;                /* program -> App */
static guint sample_no;
static gint64 last_time;

typedef struct {
	char *name, *icon;
} App;

/* ---- Reading ---- */

/* PATH (relative to /proc) into buf; its length, or -1. OWNER, if given, gets the
 * file's owner: a process's files belong to the user it runs as. */
static ssize_t read_proc(const char *path, uid_t *owner)
{
	int fd = openat(procfd, path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	if (owner) {
		struct stat st;
		if (fstat(fd, &st) == 0)
			*owner = st.st_uid;
	}
	ssize_t n = read(fd, buf, sizeof buf - 1);
	int e = errno;
	close(fd);
	if (n < 0) {
		errno = e;
		return -1;
	}
	buf[n] = 0;
	return n;
}

const char *user_name(uid_t uid)
{
	if (!users)
		users = g_hash_table_new_full(NULL, NULL, NULL, g_free);
	char *name = g_hash_table_lookup(users, GUINT_TO_POINTER(uid));
	if (!name) {
		struct passwd *pw = getpwuid(uid);
		name = pw ? g_strdup(pw->pw_name) : g_strdup_printf("%u", (unsigned)uid);
		g_hash_table_insert(users, GUINT_TO_POINTER(uid), name);
	}
	return name;
}

/* ---- Programs' names and icons, from their .desktop files ---- */

/* The program an Exec line runs: past "g4-run SET", "env" and VAR=value. ARGS: how many
 * words follow it that aren't field codes (%F, %U...): 0 when it runs the program alone. */
static char *program_of(const char *exec, int *args)
{
	g_auto(GStrv) argv = NULL;
	if (!exec || !g_shell_parse_argv(exec, NULL, &argv, NULL))
		return NULL;
	int i = 0;
	if (argv[i] && g_str_has_suffix(argv[i], "g4-run"))
		i += argv[i + 1] ? 2 : 1;
	if (argv[i] && !strcmp(argv[i], "env"))
		i++;
	while (argv[i] && strchr(argv[i], '=') && argv[i][0] != '-')
		i++;
	if (!argv[i])
		return NULL;
	*args = 0;
	for (int k = i + 1; argv[k]; k++)
		if (!(argv[k][0] == '%' && argv[k][1] && !argv[k][2]))
			(*args)++;
	return g_path_get_basename(argv[i]);
}

static void app_free(App *a)
{
	g_free(a->name);
	g_free(a->icon);
	g_free(a);
}

static void learn(const char *key, const char *name, const char *icon)
{
	if (!key || !*key || !name)
		return;
	/* Shells and interpreters run too many things to be named after one of them. */
	static const char *generic[] = {"sh", "bash", "dash", "env", "python", "python3", "perl", "xdg-open", "sudo", "pkexec", NULL};
	if (g_strv_contains(generic, key) || g_hash_table_contains(apps, key))
		return;
	App *a = g_new0(App, 1);
	a->name = g_strdup(name);
	a->icon = g_strdup(icon);
	g_hash_table_replace(apps, g_strdup(key), a);
}

static void learn_dir(const char *dir)
{
	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d)
		return;
	for (const char *n; (n = g_dir_read_name(d));) {
		if (!g_str_has_suffix(n, ".desktop"))
			continue;
		g_autofree char *path = g_build_filename(dir, n, NULL);
		g_autoptr(GKeyFile) k = g_key_file_new();
		if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
			continue;
		g_autofree char *type = g_key_file_get_string(k, "Desktop Entry", "Type", NULL);
		if (g_strcmp0(type, "Application"))
			continue;
		g_autofree char *exec = g_key_file_get_string(k, "Desktop Entry", "Exec", NULL);
		g_autofree char *name = g_key_file_get_locale_string(k, "Desktop Entry", "Name", NULL, NULL);
		g_autofree char *icon = g_key_file_get_string(k, "Desktop Entry", "Icon", NULL);
		g_autofree char *wmclass = g_key_file_get_string(k, "Desktop Entry", "StartupWMClass", NULL);
		/* A launcher names a program only if it is that program's own: it runs the
		 * program alone, or says the program's windows are its (StartupWMClass). One
		 * that runs it to do something else ("g4-shell --open update" is Software
		 * Update; "g4-terminal -x claude-g4" is Claude) never lends its name. */
		int args = 0;
		g_autofree char *prog = program_of(exec, &args);
		g_autofree char *low = wmclass ? g_ascii_strdown(wmclass, -1) : NULL;
		if (prog && (args == 0 || (low && !g_ascii_strcasecmp(low, prog))))
			learn(prog, name, icon);
	}
	g_dir_close(d);
}

static void learn_apps(void)
{
	apps = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)app_free);
	g_autofree char *own = g_build_filename(g_get_user_data_dir(), "applications", NULL);
	learn_dir(own);
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		g_autofree char *dir = g_build_filename(*d, "applications", NULL);
		learn_dir(dir);
	}
	learn_dir("/Applications");
	learn_dir("/Applications/Utilities");
}

gboolean app_for(const char *prog, const char **name, const char **icon)
{
	if (!apps)
		learn_apps();
	g_autofree char *low = g_ascii_strdown(prog, -1);
	App *a = g_hash_table_lookup(apps, low);
	if (!a)
		return FALSE;
	*name = a->name;
	*icon = a->icon;
	return TRUE;
}

/* ---- The processes ---- */

static void proc_free(Proc *p)
{
	if (procs_gone)
		procs_gone(p);
	if (p->statfd >= 0)
		close(p->statfd);
	g_free(p->name);
	g_free(p->comm);
	g_free(p->key);
	g_free(p->icon);
	g_free(p);
}

/* What /proc/PID/stat says, after the name. */
typedef struct {
	char state;
	long long f[25];                    /* by field number: 4 parent ... 24 rss */
} Stat;

static gboolean parse_stat(char *comm, size_t comm_len, Stat *st)
{
	char *open = strchr(buf, '('), *close = strrchr(buf, ')');
	if (!open || !close || close < open || close[1] != ' ' || !close[2])
		return FALSE;
	size_t n = MIN((size_t)(close - open - 1), comm_len - 1);
	memcpy(comm, open + 1, n);
	comm[n] = 0;
	char *p = close + 2, *end;
	st->state = *p++;
	for (int field = 4; field <= 24; field++) {
		st->f[field] = strtoll(p, &end, 10);
		if (end == p)
			return FALSE;
		p = end;
	}
	return TRUE;
}

/* Whose a process is: its /proc files' owner, OWNER; but a process that can't be dumped
 * (a program given a privilege, such as Activity Monitor's own AltiVec counter, which
 * gives it up again) has them owned by root whoever runs it: its real user, from status. */
static uid_t real_uid(int pid, uid_t owner)
{
	if (owner != 0)
		return owner;
	char path[48];
	snprintf(path, sizeof path, "%d/status", pid);
	if (read_proc(path, NULL) <= 0)
		return owner;
	const char *u = strstr(buf, "\nUid:");
	return u ? (uid_t)strtoul(u + 6, NULL, 10) : owner;
}

/* A new process: its name, user and icon. */
static Proc *proc_new(int pid, const char *comm, const Stat *st, uid_t uid)
{
	Proc *p = g_new0(Proc, 1);
	p->statfd = -1;
	p->pid = pid;
	p->start = (unsigned long long)st->f[22];
	p->uid = uid;
	p->comm = g_strdup(comm);
	p->kthread = ((unsigned long)st->f[9] & KTHREAD_FLAG) != 0 || st->f[4] == 2 || pid == 2;
	p->rd = p->wr = -1;
	if (p->kthread)
		return p;

	/* The kernel keeps only 15 characters of a name: a longer one is in its command. */
	char path[48];
	snprintf(path, sizeof path, "%d/cmdline", pid);
	const char *name = comm;
	g_autofree char *arg0 = NULL;
	ssize_t n = read_proc(path, NULL);
	if (n > 0) {
		/* argv[0], or for a script (sh /path/script.sh) argv[1], whichever the name begins. */
		arg0 = g_path_get_basename(buf);
		size_t len0 = strlen(buf);
		if (strlen(comm) >= 15 && g_str_has_prefix(arg0, comm)) {
			name = arg0;
		} else if (strlen(comm) >= 15 && (ssize_t)len0 + 1 < n) {
			g_autofree char *arg1 = g_path_get_basename(buf + len0 + 1);
			if (g_str_has_prefix(arg1, comm)) {
				g_free(arg0);
				arg0 = g_steal_pointer(&arg1);
				name = arg0;
			}
		}
	}
	const char *app_name, *icon;
	if (app_for(name, &app_name, &icon) || (arg0 && app_for(arg0, &app_name, &icon))) {
		p->name = g_strdup(app_name);
		p->icon = g_strdup(icon);
	} else {
		p->name = g_strdup(name);
	}
	p->key = g_utf8_casefold(p->name, -1);
	p->user = (char *)user_name(uid);
	return p;
}

static void read_io(Proc *p, double dt)
{
	char path[48];
	snprintf(path, sizeof path, "%d/io", p->pid);
	if (read_proc(path, NULL) < 0) {
		if (errno == EACCES || errno == EPERM)
			p->io_denied = TRUE;
		return;
	}
	char *r = strstr(buf, "\nread_bytes:"), *w = strstr(buf, "\nwrite_bytes:");
	if (!r || !w)
		return;
	gint64 rd = g_ascii_strtoll(r + 12, NULL, 10), wr = g_ascii_strtoll(w + 13, NULL, 10);
	if (p->rd >= 0 && dt > 0)
		p->io_rate = MAX(0, (double)((rd - p->rd) + (wr - p->wr))) / dt;
	p->rd = rd;
	p->wr = wr;
}

static void read_statm(Proc *p)
{
	char path[48];
	snprintf(path, sizeof path, "%d/statm", p->pid);
	if (read_proc(path, NULL) <= 0)
		return;
	/* size resident shared ...: pages. What isn't shared is the process's own. */
	char *e;
	strtoull(buf, &e, 10);
	unsigned long long res = strtoull(e, &e, 10), shared = strtoull(e, &e, 10);
	p->rss = (guint64)res * page_size;
	p->shared = (guint64)MIN(shared, res) * page_size;
}

static void update(Proc *p, const Stat *st, double dt, gboolean fresh)
{
	p->state = st->state;
	p->ppid = (int)st->f[4];
	p->minflt = (unsigned long)st->f[10];
	p->majflt = (unsigned long)st->f[12];
	p->priority = (long)st->f[18];
	p->nice = (long)st->f[19];
	p->threads = (int)st->f[20];
	p->vsize = (guint64)st->f[23];
	p->rss = (guint64)MAX(0, st->f[24]) * page_size;
	unsigned long long ticks = (unsigned long long)(st->f[14] + st->f[15]);
	p->cpu = !fresh && dt > 0 && ticks >= p->ticks ? 100.0 * (double)(ticks - p->ticks) / (dt * proc_hz) : 0;
	p->cpu = MIN(p->cpu, 100.0 * ncpus);    /* the clock ticks' rounding can overshoot a little */
	p->ticks = ticks;

	/* The memory it shares: only for the Memory view (its total is in stat). */
	if (act_needs & NEED_MEMORY)
		read_statm(p);
	p->shared = MIN(p->shared, p->rss);
	/* Disk reads and writes: for the Disk and Energy views. */
	if ((act_needs & NEED_IO) && !p->io_denied)
		read_io(p, fresh || !p->io_fresh ? 0 : dt);
	p->io_fresh = (act_needs & NEED_IO) != 0;
	if (!p->io_fresh)
		p->io_rate = 0;

	/* Energy impact, an estimate: the processor is what a G4 spends its power on, so
	 * it is mostly the share of one processor used, with a little for each megabyte a
	 * second read or written. Over a minute, it becomes the average. */
	p->energy = p->cpu + p->io_rate / 1048576.0;
	if (fresh || dt <= 0)
		p->avg_energy = p->energy;
	else
		p->avg_energy += (p->energy - p->avg_energy) * MIN(1.0, dt / 60.0);
}

void procs_init(void)
{
	proc_hz = sysconf(_SC_CLK_TCK);
	if (proc_hz <= 0)
		proc_hz = 100;
	ncpus = MAX(1, (int)sysconf(_SC_NPROCESSORS_ONLN));
	page_size = sysconf(_SC_PAGESIZE);
	if (page_size <= 0)
		page_size = 4096;
	procfd = open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	procs = g_hash_table_new_full(NULL, NULL, NULL, (GDestroyNotify)proc_free);
}

void procs_sample(void)
{
	gint64 now = g_get_monotonic_time();
	double dt = last_time ? (now - last_time) / 1e6 : 0;
	last_time = now;
	sample_no++;
	ProcTotals t = {0};
	t.interval = dt;
	DIR *d = fdopendir(dup(procfd));
	if (!d)
		return;
	rewinddir(d);
	char comm[64];
	for (struct dirent *e; (e = readdir(d));) {
		if (e->d_name[0] < '1' || e->d_name[0] > '9')
			continue;
		int pid = atoi(e->d_name);
		Proc *p = g_hash_table_lookup(procs, GINT_TO_POINTER(pid));
		/* A kernel thread does nothing to see: look again only now and then. */
		if (p && p->kthread && sample_no % 16) {
			p->seen = sample_no;
			t.kthreads++;
			continue;
		}
		/* Its stat: through the handle kept from last time (one system call, not three),
		 * else opened afresh. A handle on a process that has gone reads nothing. */
		uid_t uid = p ? p->uid : 0, owner = p ? p->owner : 0;
		ssize_t n = -1;
		int fd = -1;
		if (p && p->statfd >= 0) {
			n = pread(p->statfd, buf, sizeof buf - 1, 0);
			struct stat sb;
			if (n > 0 && sample_no % 16 == 0 && fstat(p->statfd, &sb) == 0)
				owner = sb.st_uid;          /* now and then: a process can change user */
			if (n <= 0) {
				close(p->statfd);
				p->statfd = -1;
			}
		}
		if (n <= 0) {
			char path[48];
			snprintf(path, sizeof path, "%d/stat", pid);
			fd = openat(procfd, path, O_RDONLY | O_CLOEXEC);
			struct stat sb;
			if (fd < 0)
				continue;           /* gone already */
			if (fstat(fd, &sb) == 0)
				owner = sb.st_uid;
			n = pread(fd, buf, sizeof buf - 1, 0);
			if (n <= 0) {
				close(fd);
				continue;
			}
		}
		buf[n] = 0;
		Stat st;
		if (!parse_stat(comm, sizeof comm, &st)) {
			if (fd >= 0)
				close(fd);
			continue;
		}
		gboolean fresh = FALSE;
		if (p && p->start != (unsigned long long)st.f[22]) {
			g_hash_table_remove(procs, GINT_TO_POINTER(pid));
			p = NULL;
		}
		if (!p || owner != p->owner)
			uid = real_uid(pid, owner);
		if (!p) {
			p = proc_new(pid, comm, &st, uid);
			g_hash_table_insert(procs, GINT_TO_POINTER(pid), p);
			fresh = TRUE;
		}
		if (fd >= 0) {
			if (p->kthread || p->statfd >= 0)
				close(fd);
			else
				p->statfd = fd;
		}
		p->seen = sample_no;
		if (p->kthread) {
			t.kthreads++;
			continue;
		}
		p->owner = owner;
		if (p->uid != uid) {
			p->uid = uid;
			p->user = (char *)user_name(uid);
		}
		update(p, &st, dt, fresh);
		t.processes++;
		t.threads += p->threads;
		t.energy += p->energy;
	}
	closedir(d);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, procs);
	while (g_hash_table_iter_next(&it, &k, &v))
		if (((Proc *)v)->seen != sample_no)
			g_hash_table_iter_remove(&it);
	proc_totals = t;
}

/* A view that needs more has just been chosen: read it now, between samples. (Rates
 * start at the next sample.) */
void procs_read_extras(void)
{
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, procs);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		Proc *p = v;
		if (p->kthread)
			continue;
		if (act_needs & NEED_MEMORY)
			read_statm(p);
		if ((act_needs & NEED_IO) && !p->io_denied && !p->io_fresh)
			read_io(p, 0);
	}
}

GHashTable *procs_table(void)
{
	return procs;
}

Proc *procs_find(int pid, unsigned long long start)
{
	Proc *p = procs ? g_hash_table_lookup(procs, GINT_TO_POINTER(pid)) : NULL;
	return p && p->start == start ? p : NULL;
}

gboolean proc_alive(int pid, unsigned long long start)
{
	char path[48];
	snprintf(path, sizeof path, "%d/stat", pid);
	char comm[64];
	Stat st;
	if (read_proc(path, NULL) <= 0 || !parse_stat(comm, sizeof comm, &st))
		return FALSE;
	return (unsigned long long)st.f[22] == start && st.state != 'Z' && st.state != 'X';
}
