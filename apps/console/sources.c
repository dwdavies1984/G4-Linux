/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The logs, read and followed.
 *
 *   Session            ~/.local/share/g4linux/session.log: what the desktop's programs
 *                      say (g4-dm sends each session's output there), and the last
 *                      session's in session.log.old
 *   Kernel             /dev/kmsg, the kernel's messages, as dmesg shows them
 *   System, Everything /var/log/messages and /var/log/syslog (sysklogd's)
 *   Login Window       /var/log/g4-dm.log
 *   X Server           /var/log/Xorg.0.log (or ~/.local/share/xorg's)
 *   and the rest of /var/log's logs, and ~/.local/share/g4linux's.
 *
 * A file's last 3 MB are read in a thread; then a file monitor (inotify) says when it
 * grows, and only what's new is read; /dev/kmsg is watched for its next message. Nothing
 * runs while nothing is written. A log only root may read is read through
 * g4-console-read, run by pkexec (an administrator's password, kept for five minutes). */
#include "console.h"
#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_READ (3 << 20)      /* a log's last 3 MB */
#define MAX_LINE 4000           /* (a longer line is cut) */

static Source *source_new(const char *name, const char *path, int kind, int section)
{
	Source *s = g_new0(Source, 1);
	s->name = g_strdup(name);
	s->path = g_strdup(path);
	s->kind = kind;
	s->section = section;
	s->fd = -1;
	s->locked = kind == SRC_FILE && g_file_test(path, G_FILE_TEST_EXISTS) && g_access(path, R_OK) != 0;
	if (kind == SRC_KERNEL) {
		int fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		s->locked = fd < 0 && (errno == EPERM || errno == EACCES);
		if (fd >= 0)
			close(fd);
	}
	return s;
}

void source_free(Source *s)
{
	source_close(s);
	g_free(s->name);
	g_free(s->path);
	g_free(s->error);
	g_free(s);
}

static gint by_name(gconstpointer a, gconstpointer b)
{
	return g_strcmp0(*(const char *const *)a, *(const char *const *)b);
}

GPtrArray *sources_find(void)
{
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)source_free);
	char *mine = g_build_filename(g_get_user_data_dir(), "g4linux", NULL);
	char *session = g_build_filename(mine, "session.log", NULL), *old = g_strconcat(session, ".old", NULL);
	g_ptr_array_add(a, source_new("Session", session, SRC_FILE, 0));
	g_ptr_array_add(a, source_new("Kernel", "kernel", SRC_KERNEL, 0));
	if (g_file_test("/var/log/messages", G_FILE_TEST_EXISTS))
		g_ptr_array_add(a, source_new("System", "/var/log/messages", SRC_FILE, 0));
	if (g_file_test("/var/log/syslog", G_FILE_TEST_EXISTS))
		g_ptr_array_add(a, source_new("Everything", "/var/log/syslog", SRC_FILE, 0));
	if (g_file_test(old, G_FILE_TEST_EXISTS))
		g_ptr_array_add(a, source_new("Previous Session", old, SRC_FILE, 1));
	if (g_file_test("/var/log/g4-dm.log", G_FILE_TEST_EXISTS))
		g_ptr_array_add(a, source_new("Login Window", "/var/log/g4-dm.log", SRC_FILE, 1));
	char *xorg = g_build_filename(g_get_user_data_dir(), "xorg", "Xorg.0.log", NULL);
	const char *x = g_file_test("/var/log/Xorg.0.log", G_FILE_TEST_EXISTS) ? "/var/log/Xorg.0.log" : xorg;
	if (g_file_test(x, G_FILE_TEST_EXISTS))
		g_ptr_array_add(a, source_new("X Server", x, SRC_FILE, 1));
	/* the rest: /var/log's own logs, and ours */
	const char *dirs[] = {"/var/log", mine};
	for (int d = 0; d < 2; d++) {
		GDir *dir = g_dir_open(dirs[d], 0, NULL);
		GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
		const char *n;
		while (dir && (n = g_dir_read_name(dir)))
			if ((g_str_has_suffix(n, ".log") || g_str_has_suffix(n, ".err")) && strcmp(n, "g4-dm.log") && strcmp(n, "session.log") &&
			    !g_str_has_prefix(n, "Xorg.") && !g_str_has_prefix(n, "emerge"))
				g_ptr_array_add(names, g_strdup(n));
		if (dir)
			g_dir_close(dir);
		g_ptr_array_sort(names, by_name);
		for (guint i = 0; i < names->len; i++) {
			const char *nm = names->pdata[i];
			char *p = g_build_filename(dirs[d], nm, NULL);
			if (g_file_test(p, G_FILE_TEST_IS_REGULAR))
				g_ptr_array_add(a, source_new(nm, p, SRC_FILE, 1));
			g_free(p);
		}
		g_ptr_array_unref(names);
	}
	g_free(xorg);
	g_free(mine);
	g_free(session);
	g_free(old);
	return a;
}

const char *entry_text(Source *s, Entry *e, guint *len)
{
	if (len)
		*len = e->len;
	return (const char *)s->text->data + e->start;
}

/* ---- Lines ---- */

static void add_line(GByteArray *text, GArray *entries, const char *line, gsize len, char level)
{
	while (len && (line[len - 1] == '\r' || line[len - 1] == ' '))
		len--;
	if (!len)
		return;
	len = MIN(len, MAX_LINE);
	Entry e;
	e.start = text->len;
	e.len = (guint32)len;
	/* (tabs and other controls as spaces, so a row is one line) */
	g_byte_array_append(text, (const guint8 *)line, (guint)len);
	for (gsize i = 0; i < len; i++)
		if (text->data[e.start + i] < 0x20)
			text->data[e.start + i] = ' ';
	parse_line((const char *)text->data + e.start, e.len, &e);
	if (level)
		e.level = level;
	g_array_append_val(entries, e);
}

/* buf's complete lines (with what was left over before it); what's left over kept. */
static void add_lines(GByteArray *text, GArray *entries, GByteArray *partial, const char *buf, gsize n)
{
	gsize at = 0;
	while (at < n) {
		const char *nl = memchr(buf + at, '\n', n - at);
		if (!nl) {
			g_byte_array_append(partial, (const guint8 *)buf + at, (guint)(n - at));
			break;
		}
		gsize len = (gsize)(nl - (buf + at));
		if (partial->len) {
			g_byte_array_append(partial, (const guint8 *)buf + at, (guint)len);
			add_line(text, entries, (const char *)partial->data, partial->len, 0);
			g_byte_array_set_size(partial, 0);
		} else
			add_line(text, entries, buf + at, len, 0);
		at += len + 1;
	}
}

/* ---- A file: its end, read in a thread ---- */

typedef struct {
	char *path;
	GByteArray *text, *partial;
	GArray *entries;
	goffset offset;
	char *error;
} Read;

static void read_free(Read *r)
{
	g_free(r->path);
	if (r->text)
		g_byte_array_unref(r->text);
	if (r->partial)
		g_byte_array_unref(r->partial);
	if (r->entries)
		g_array_unref(r->entries);
	g_free(r->error);
	g_free(r);
}

static void read_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	(void)c;
	Read *r = data;
	int fd = open(r->path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		r->error = g_strdup(g_strerror(errno));
		g_task_return_boolean(t, FALSE);
		return;
	}
	struct stat st;
	fstat(fd, &st);
	goffset from = st.st_size > MAX_READ ? st.st_size - MAX_READ : 0;
	gsize want = (gsize)(st.st_size - from), got = 0;
	char *buf = g_malloc(want + 1);
	if (from)
		lseek(fd, from, SEEK_SET);
	while (got < want) {
		ssize_t n = read(fd, buf + got, want - got);
		if (n <= 0)
			break;
		got += (gsize)n;
	}
	close(fd);
	gsize start = 0;
	if (from) {   /* (begun mid-line: from the next one) */
		const char *nl = memchr(buf, '\n', got);
		start = nl ? (gsize)(nl - buf) + 1 : got;
	}
	r->text = g_byte_array_sized_new((guint)(got - start + 64));
	r->entries = g_array_sized_new(FALSE, FALSE, sizeof(Entry), (guint)((got - start) / 80 + 16));
	r->partial = g_byte_array_new();
	add_lines(r->text, r->entries, r->partial, buf + start, got - start);
	r->offset = from + (goffset)got;
	g_free(buf);
	g_task_return_boolean(t, TRUE);
}

static void notify(Source *s, guint from)
{
	if (s->changed)
		s->changed(s, from, s->data);
}

static void file_open(Source *s);

/* The file grew: what's new. (Shorter than before: cut back, or a new one: read again.) */
static void file_more(Source *s)
{
	int fd = open(s->path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	struct stat st;
	fstat(fd, &st);
	if (st.st_size < s->offset) {
		close(fd);
		g_clear_object(&s->monitor);
		file_open(s);
		return;
	}
	guint from = s->entries->len;
	char buf[65536];
	lseek(fd, s->offset, SEEK_SET);
	ssize_t n;
	while ((n = read(fd, buf, sizeof buf)) > 0) {
		add_lines(s->text, s->entries, s->partial, buf, (gsize)n);
		s->offset += n;
	}
	close(fd);
	if (s->entries->len > from)
		notify(s, from);
}

static void on_file_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, Source *s)
{
	(void)m;
	(void)f;
	(void)o;
	if (e == G_FILE_MONITOR_EVENT_CHANGED || e == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT || e == G_FILE_MONITOR_EVENT_CREATED)
		file_more(s);
}

static void file_read(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)o;
	Source *s = u;
	GTask *t = G_TASK(res);
	Read *r = g_task_get_task_data(t);
	gboolean ok = g_task_propagate_boolean(t, NULL);
	if (g_cancellable_is_cancelled(g_task_get_cancellable(t)))
		return;
	if (!ok) {
		g_free(s->error);
		s->error = g_strdup(r->error);
		notify(s, 0);
		return;
	}
	g_byte_array_unref(s->text);
	g_array_unref(s->entries);
	g_byte_array_unref(s->partial);
	s->text = g_steal_pointer(&r->text);
	s->entries = g_steal_pointer(&r->entries);
	s->partial = g_steal_pointer(&r->partial);
	s->offset = r->offset;
	s->cleared = MIN(s->cleared, s->entries->len);
	s->loaded = TRUE;
	GFile *f = g_file_new_for_path(s->path);
	s->monitor = g_file_monitor_file(f, G_FILE_MONITOR_NONE, NULL, NULL);
	g_object_unref(f);
	if (s->monitor) {
		g_file_monitor_set_rate_limit(s->monitor, 300);
		g_signal_connect(s->monitor, "changed", G_CALLBACK(on_file_changed), s);
	}
	notify(s, 0);
}

static void file_open(Source *s)
{
	Read *r = g_new0(Read, 1);
	r->path = g_strdup(s->path);
	GTask *t = g_task_new(NULL, s->cancel, file_read, s);
	g_task_set_task_data(t, r, (GDestroyNotify)read_free);
	g_task_run_in_thread(t, read_thread);
	g_object_unref(t);
}

/* ---- The kernel: /dev/kmsg, "priority,sequence,microseconds,flags;message" ---- */

static gint64 boot_wall;   /* the time the Mac started, in microseconds since 1970 */

static void kmsg_record(Source *s, char *rec, gssize n)
{
	char *semi = memchr(rec, ';', (gsize)n);
	if (!semi)
		return;
	*semi = 0;
	int pri = 6;
	guint64 usec = 0;
	sscanf(rec, "%d,%*u,%" G_GUINT64_FORMAT, &pri, &usec);
	char *msg = semi + 1, *end = memchr(msg, '\n', (gsize)(n - (msg - rec)));
	gsize ml = end ? (gsize)(end - msg) : (gsize)(n - (msg - rec));
	time_t secs = (time_t)((boot_wall + (gint64)usec) / G_USEC_PER_SEC);
	struct tm tm;
	localtime_r(&secs, &tm);
	char when[32];
	strftime(when, sizeof when, "%H:%M:%S", &tm);
	GString *line = g_string_new(NULL);
	g_string_append_printf(line, "%s.%03d kernel: ", when, (int)(((boot_wall + (gint64)usec) % G_USEC_PER_SEC) / 1000));
	g_string_append_len(line, msg, (gssize)ml);
	int lv = pri & 7;
	add_line(s->text, s->entries, line->str, line->len, lv <= 3 ? 'E' : lv == 4 ? 'W' : 0);
	g_string_free(line, TRUE);
}

static void kmsg_read(Source *s)
{
	char rec[8192];
	for (;;) {
		gssize n = read(s->fd, rec, sizeof rec - 1);
		if (n < 0 && errno == EPIPE)
			continue;   /* (overwritten before it was read: the next) */
		if (n <= 0)
			break;
		rec[n] = 0;
		kmsg_record(s, rec, n);
	}
}

static gboolean on_kmsg(gint fd, GIOCondition c, gpointer u)
{
	(void)fd;
	(void)c;
	Source *s = u;
	guint from = s->entries->len;
	kmsg_read(s);
	if (s->entries->len > from)
		notify(s, from);
	return G_SOURCE_CONTINUE;
}

static void kernel_open(Source *s)
{
	s->fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (s->fd < 0) {
		s->locked = errno == EPERM || errno == EACCES;
		g_free(s->error);
		s->error = g_strdup(g_strerror(errno));
		notify(s, 0);
		return;
	}
	struct timespec rt, bt;
	clock_gettime(CLOCK_REALTIME, &rt);
	clock_gettime(CLOCK_BOOTTIME, &bt);
	boot_wall = (rt.tv_sec - bt.tv_sec) * G_USEC_PER_SEC + (rt.tv_nsec - bt.tv_nsec) / 1000;
	kmsg_read(s);
	s->loaded = TRUE;
	s->watch = g_unix_fd_add(s->fd, G_IO_IN, on_kmsg, s);
	notify(s, 0);
}

/* ---- As an administrator: g4-console-read's output, through pkexec ---- */

static void helper_more(GObject *o, GAsyncResult *res, gpointer u);

static void helper_next(Source *s)
{
	g_input_stream_read_bytes_async(g_subprocess_get_stdout_pipe(s->helper), 65536, G_PRIORITY_LOW, s->cancel, helper_more, s);
}

static void helper_more(GObject *o, GAsyncResult *res, gpointer u)
{
	GBytes *b = g_input_stream_read_bytes_finish(G_INPUT_STREAM(o), res, NULL);
	if (!b)
		return;    /* (cancelled: the source closed) */
	Source *s = u;
	gsize n;
	const char *d = g_bytes_get_data(b, &n);
	if (!n) {      /* the helper ended: refused, or its file gone */
		if (!s->entries->len) {
			g_free(s->error);
			s->error = g_strdup("It wasn\xe2\x80\x99t allowed.");
			s->elevated = FALSE;
			notify(s, 0);
		}
		g_bytes_unref(b);
		return;
	}
	guint from = s->entries->len;
	add_lines(s->text, s->entries, s->partial, d, n);
	g_bytes_unref(b);
	s->loaded = TRUE;
	if (s->entries->len > from || !from)
		notify(s, from);
	helper_next(s);
}

void source_unlock(Source *s)
{
	source_close(s);
	s->text = g_byte_array_new();
	s->entries = g_array_new(FALSE, FALSE, sizeof(Entry));
	s->partial = g_byte_array_new();
	s->cancel = g_cancellable_new();
	g_clear_pointer(&s->error, g_free);
	const char *elevate = g_getenv("G4_CONSOLE_ELEVATE"), *helper = g_getenv("G4_CONSOLE_HELPER");
	if (!elevate)
		elevate = "pkexec";
	if (!helper)
		helper = "/usr/libexec/g4linux/g4-console-read";
	GPtrArray *argv = g_ptr_array_new();
	char **el = NULL;     /* (G4_CONSOLE_ELEVATE, for tests: "sudo -n", or "" for none) */
	if (*elevate && g_shell_parse_argv(elevate, NULL, &el, NULL))
		for (int i = 0; el[i]; i++)
			g_ptr_array_add(argv, el[i]);
	g_ptr_array_add(argv, (gpointer)helper);
	g_ptr_array_add(argv, s->kind == SRC_KERNEL ? "kernel" : s->path);
	g_ptr_array_add(argv, NULL);
	GError *e = NULL;
	s->helper = g_subprocess_newv((const char *const *)argv->pdata, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &e);
	g_ptr_array_unref(argv);
	g_strfreev(el);
	if (!s->helper) {
		s->error = g_strdup(e ? e->message : "It couldn\xe2\x80\x99t be read.");
		g_clear_error(&e);
		notify(s, 0);
		return;
	}
	s->elevated = TRUE;
	helper_next(s);
	notify(s, 0);
}

/* ---- Opening and closing ---- */

void source_open(Source *s)
{
	source_close(s);
	s->text = g_byte_array_new();
	s->entries = g_array_new(FALSE, FALSE, sizeof(Entry));
	s->partial = g_byte_array_new();
	s->cancel = g_cancellable_new();
	g_clear_pointer(&s->error, g_free);
	if (s->kind == SRC_FILE)
		s->locked = g_file_test(s->path, G_FILE_TEST_EXISTS) && g_access(s->path, R_OK) != 0;
	if (s->locked) {
		notify(s, 0);
		return;
	}
	if (s->kind == SRC_KERNEL)
		kernel_open(s);
	else if (!g_file_test(s->path, G_FILE_TEST_EXISTS)) {
		/* (none yet: shown as it comes) */
		s->loaded = TRUE;
		char *dir = g_path_get_dirname(s->path);
		g_mkdir_with_parents(dir, 0700);
		g_free(dir);
		GFile *f = g_file_new_for_path(s->path);
		s->monitor = g_file_monitor_file(f, G_FILE_MONITOR_NONE, NULL, NULL);
		g_object_unref(f);
		if (s->monitor)
			g_signal_connect(s->monitor, "changed", G_CALLBACK(on_file_changed), s);
		notify(s, 0);
	} else
		file_open(s);
}

void source_close(Source *s)
{
	if (s->cancel) {
		g_cancellable_cancel(s->cancel);
		g_clear_object(&s->cancel);
	}
	g_clear_object(&s->monitor);
	if (s->watch) {
		g_source_remove(s->watch);
		s->watch = 0;
	}
	if (s->fd >= 0) {
		close(s->fd);
		s->fd = -1;
	}
	if (s->helper) {
		g_subprocess_force_exit(s->helper);
		g_clear_object(&s->helper);
	}
	s->elevated = FALSE;
	g_clear_pointer(&s->text, g_byte_array_unref);
	g_clear_pointer(&s->entries, g_array_unref);
	g_clear_pointer(&s->partial, g_byte_array_unref);
	s->offset = 0;
	s->loaded = FALSE;
}
