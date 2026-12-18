/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * search.h: Search (G4 Linux 27), in g4-shell.
 *
 * Command-Space, or the magnifying glass at the menu bar's right: a wide field near
 * the top of the screen, in frosted glass. What it finds comes as you type, in a list
 * under it in groups, with the one chosen shown large beside the list:
 *
 *   Top Hit          the best of the rest
 *   Programs         the launchers in /Applications and the programs in the menus
 *   System Settings  its panes (g4-settings PANE)
 *   Calculator       a sum, worked out here: "2*(3+4)", "sqrt 2 * pi"
 *   Conversion       "10 km in miles", "30 c in f", "2 cups to ml"
 *   Folders, Documents   by name, anywhere under home, newest first
 *   Search the Web   DuckDuckGo, in the browser
 *
 * Up and Down choose, Return opens (a sum's answer is copied), Command-Return shows a
 * file in Files, Escape (or Command-Space again) closes.
 *
 * Files are found without an indexer at night, which on a G4 would run the fans flat
 * out for minutes. The first search of a session walks the home folder on a thread of
 * the lowest priority (CPU and disk), eight folders deep, hidden ones left out, and
 * what it finds is searched as it comes. The names are kept in
 * ~/.cache/g4linux/search.db, so the next session starts with them and reads again only
 * the folders whose times say they changed; inotify keeps it right while the session
 * runs.
 *
 * Included by g4-shell.c after capture.h.
 */
#include <sys/inotify.h>

#define SR_W 680                 /* the window's width (less on a narrow screen) */
#define SR_FIELD 54              /* the field's height */
#define SR_LIST_H 356            /* the results' height */
#define SR_LIST_W 270            /* the list's width; the preview has the rest */
#define SR_ROW 22
#define SR_HEAD 21
#define SR_DEPTH 8               /* how deep under home the files are looked for */
#define SR_MAX_ENTRIES 150000    /* names kept, at most (about 8 MB) */

enum { R_TOP, R_PROGRAM, R_PANE, R_CALC, R_CONVERT, R_FOLDER, R_FILE, R_WEB, R_DEFINE, R_KINDS };
static const char *sr_heads[] = {"Top Hit", "Programs", "System Settings", "Calculator", "Conversion",
				 "Folders", "Documents", "Web", "Definition"};
static const int sr_most[] = {1, 6, 4, 1, 1, 5, 10, 1, 1};

typedef struct {
	int kind;                /* what it is (R_PROGRAM...); a top hit keeps its own kind */
	char *name, *detail;     /* the name shown; a line under it in the preview */
	char *cmd;               /* a program's command, a pane's id, a sum's answer */
	char *path;              /* a file's or a launcher's */
	char *icon;              /* an icon's name, or a picture's path */
	double r, g, b;          /* a pane's colour */
	gint64 mtime;
	int score;
} Hit;

static void hit_free(gpointer p)
{
	Hit *h = p;
	g_free(h->name);
	g_free(h->detail);
	g_free(h->cmd);
	g_free(h->path);
	g_free(h->icon);
	g_free(h);
}

/* ------------------------------------------------------- The home index -- */

typedef struct { char *name; gint64 mtime; gboolean dir; } SEnt;
typedef struct { char *rel; gint64 mtime; GArray *kids; int wd; gboolean seen; } SDir;

static struct {
	GMutex lock;
	GHashTable *dirs;        /* rel ("" for home, "Documents/Work") -> SDir */
	GHashTable *wds;         /* inotify watch -> SDir's rel */
	int fd, max_watches, watches;
	guint fd_source, save_timer;
	gboolean walking, dirty, started;
	gsize entries;
	guint generation;        /* goes up as the walk finds more, for the window to search again */
} idx = {.fd = -1};

static void sent_clear(gpointer p) { g_free(((SEnt *)p)->name); }

static void sdir_free(gpointer p)
{
	SDir *d = p;
	g_free(d->rel);
	if (d->kids)
		g_array_unref(d->kids);
	g_free(d);
}

static char *idx_db(void) { return g_build_filename(g_get_user_cache_dir(), "g4linux", "search.db", NULL); }

static char *idx_abs(const char *rel) { return *rel ? g_build_filename(g_get_home_dir(), rel, NULL) : g_strdup(g_get_home_dir()); }

/* Not searched: hidden folders, and the ones programs fill with thousands of their own. */
static gboolean idx_skip(const char *name)
{
	return name[0] == '.' || !strcmp(name, "node_modules") || !strcmp(name, "__pycache__") || strchr(name, '\n');
}

/* Read what the last session knew. (On the walker's thread.) */
static void idx_load(void)
{
	g_autofree char *f = idx_db(), *text = NULL;
	gsize len;
	if (!g_file_get_contents(f, &text, &len, NULL) || !g_str_has_prefix(text, "G4SEARCH 1\n"))
		return;
	SDir *cur = NULL;
	g_mutex_lock(&idx.lock);
	for (char *l = strchr(text, '\n') + 1, *end; l && *l; l = end ? end + 1 : NULL) {
		end = strchr(l, '\n');
		if (end)
			*end = 0;
		char *t1 = strchr(l, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
		if (!t1 || !t2)
			continue;
		gint64 mt = g_ascii_strtoll(t1 + 1, NULL, 10);
		if (l[0] == 'D') {
			cur = g_new0(SDir, 1);
			cur->rel = g_strdup(t2 + 1);
			cur->mtime = mt;
			cur->wd = -1;
			cur->kids = g_array_new(FALSE, FALSE, sizeof(SEnt));
			g_array_set_clear_func(cur->kids, sent_clear);
			g_hash_table_replace(idx.dirs, cur->rel, cur);
		} else if (cur && (l[0] == 'f' || l[0] == 'd')) {
			SEnt e = {g_strdup(t2 + 1), mt, l[0] == 'd'};
			g_array_append_val(cur->kids, e);
			idx.entries++;
		}
	}
	idx.generation++;
	g_mutex_unlock(&idx.lock);
}

/* Write it down for the next session. (On a thread; the lock held only to copy.) */
static void idx_save_thread(GTask *t, gpointer s, gpointer d, GCancellable *c)
{
	(void)s; (void)d; (void)c;
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 19);
	GString *out = g_string_sized_new(1 << 20);
	g_string_append(out, "G4SEARCH 1\n");
	g_mutex_lock(&idx.lock);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, idx.dirs);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		SDir *dir = v;
		g_string_append_printf(out, "D\t%" G_GINT64_FORMAT "\t%s\n", dir->mtime, dir->rel);
		for (guint i = 0; dir->kids && i < dir->kids->len; i++) {
			SEnt *e = &g_array_index(dir->kids, SEnt, i);
			g_string_append_printf(out, "%c\t%" G_GINT64_FORMAT "\t%s\n", e->dir ? 'd' : 'f', e->mtime, e->name);
		}
	}
	idx.dirty = FALSE;
	g_mutex_unlock(&idx.lock);
	g_autofree char *f = idx_db(), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0700);
	g_file_set_contents_full(f, out->str, out->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
	g_string_free(out, TRUE);
	g_task_return_boolean(t, TRUE);
}

static gboolean idx_save(gpointer u)
{
	(void)u;
	idx.save_timer = 0;
	GTask *t = g_task_new(NULL, NULL, NULL, NULL);
	g_task_run_in_thread(t, idx_save_thread);
	g_object_unref(t);
	return G_SOURCE_REMOVE;
}

static void idx_changed(void)
{
	idx.dirty = TRUE;
	idx.generation++;
	if (!idx.save_timer && !idx.walking)
		idx.save_timer = g_timeout_add_seconds(90, idx_save, NULL);
}

/* inotify on a folder: what's put in it, taken out, renamed or written. */
static void idx_watch(SDir *d)
{
	if (idx.fd < 0 || d->wd >= 0 || idx.watches >= idx.max_watches)
		return;
	g_autofree char *abs = idx_abs(d->rel);
	d->wd = inotify_add_watch(idx.fd, abs, IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE |
							 IN_ONLYDIR | IN_DONT_FOLLOW | IN_EXCL_UNLINK);
	if (d->wd >= 0) {
		idx.watches++;
		g_hash_table_replace(idx.wds, GINT_TO_POINTER(d->wd), g_strdup(d->rel));
	}
}

/* A folder's names, as they are on the disk now. (On the walker's thread.) */
static GArray *idx_list(const char *rel)
{
	g_autofree char *abs = idx_abs(rel);
	g_autoptr(GFile) f = g_file_new_for_path(abs);
	g_autoptr(GFileEnumerator) en = g_file_enumerate_children(f, "standard::name,standard::type,time::modified",
								  G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
	if (!en)
		return NULL;
	GArray *kids = g_array_new(FALSE, FALSE, sizeof(SEnt));
	g_array_set_clear_func(kids, sent_clear);
	GFileInfo *info;
	while ((info = g_file_enumerator_next_file(en, NULL, NULL))) {
		const char *name = g_file_info_get_name(info);
		if (name[0] != '.' && !strchr(name, '\n') && !strchr(name, '\t')) {
			SEnt e = {g_strdup(name), g_file_info_get_attribute_uint64(info, "time::modified"),
				  g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY};
			g_array_append_val(kids, e);
		}
		g_object_unref(info);
	}
	return kids;
}

static gboolean idx_progress(gpointer u);

/* The walk: every folder under home (to SR_DEPTH), read again only if its time says it
 * changed since it was last read. */
static void idx_walk_thread(GTask *t, gpointer s, gpointer d, GCancellable *c)
{
	(void)s; (void)d; (void)c;
	/* The lowest priority there is, for the processor and (with CFQ or BFQ) the disk. */
	pid_t tid = (pid_t)syscall(SYS_gettid);
	setpriority(PRIO_PROCESS, (id_t)tid, 19);
#ifdef SYS_ioprio_set
	syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, tid, 3 << 13 /* IOPRIO_CLASS_IDLE */);
#endif
	if (!g_hash_table_size(idx.dirs))
		idx_load();
	g_mutex_lock(&idx.lock);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, idx.dirs);
	while (g_hash_table_iter_next(&it, &k, &v))
		((SDir *)v)->seen = FALSE;
	g_mutex_unlock(&idx.lock);

	GQueue todo = G_QUEUE_INIT;
	g_queue_push_tail(&todo, g_strdup(""));
	guint done = 0;
	while (!g_queue_is_empty(&todo)) {
		char *rel = g_queue_pop_head(&todo);
		g_autofree char *abs = idx_abs(rel);
		GStatBuf st;
		if (g_lstat(abs, &st) != 0 || !S_ISDIR(st.st_mode)) {
			g_free(rel);
			continue;
		}
		g_mutex_lock(&idx.lock);
		SDir *dir = g_hash_table_lookup(idx.dirs, rel);
		gboolean fresh = dir && dir->kids && dir->mtime == (gint64)st.st_mtime;
		g_mutex_unlock(&idx.lock);
		if (!fresh) {
			GArray *kids = idx_list(rel);
			g_mutex_lock(&idx.lock);
			dir = g_hash_table_lookup(idx.dirs, rel);
			if (!dir) {
				dir = g_new0(SDir, 1);
				dir->rel = g_strdup(rel);
				dir->wd = -1;
				g_hash_table_replace(idx.dirs, dir->rel, dir);
			}
			if (dir->kids)
				idx.entries -= dir->kids->len;
			if (dir->kids)
				g_array_unref(dir->kids);
			dir->kids = kids;
			dir->mtime = st.st_mtime;
			idx.entries += kids ? kids->len : 0;
			idx.dirty = TRUE;
			g_mutex_unlock(&idx.lock);
		}
		g_mutex_lock(&idx.lock);
		dir->seen = TRUE;
		int depth = *rel ? 1 : 0;
		for (const char *p = rel; *p; p++)
			depth += *p == '/';
		for (guint i = 0; dir->kids && i < dir->kids->len && depth < SR_DEPTH && idx.entries < SR_MAX_ENTRIES; i++) {
			SEnt *e = &g_array_index(dir->kids, SEnt, i);
			if (e->dir && !idx_skip(e->name))
				g_queue_push_tail(&todo, *rel ? g_build_filename(rel, e->name, NULL) : g_strdup(e->name));
		}
		g_mutex_unlock(&idx.lock);
		g_free(rel);
		if (++done % 150 == 0)
			g_idle_add(idx_progress, NULL);
	}
	/* Folders that are gone. */
	g_mutex_lock(&idx.lock);
	g_hash_table_iter_init(&it, idx.dirs);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		SDir *dir = v;
		if (!dir->seen) {
			if (dir->kids)
				idx.entries -= dir->kids->len;
			g_hash_table_iter_remove(&it);
			idx.dirty = TRUE;
		}
	}
	g_mutex_unlock(&idx.lock);
	g_task_return_boolean(t, TRUE);
}

/* Watch the folders the walk found (on the main thread: inotify's table is ours). */
static void idx_watch_all(void)
{
	g_mutex_lock(&idx.lock);
	GHashTableIter it;
	gpointer k, v;
	/* The shallowest first, if there are more folders than watches. */
	for (int depth = 0; depth <= SR_DEPTH; depth++) {
		g_hash_table_iter_init(&it, idx.dirs);
		while (g_hash_table_iter_next(&it, &k, &v)) {
			SDir *dir = v;
			int dd = *dir->rel ? 1 : 0;
			for (const char *p = dir->rel; *p; p++)
				dd += *p == '/';
			if (dd == depth)
				idx_watch(dir);
		}
	}
	g_mutex_unlock(&idx.lock);
}

static gboolean idx_progress(gpointer u);
static void idx_walked(GObject *s, GAsyncResult *r, gpointer u)
{
	(void)s; (void)r; (void)u;
	idx.walking = FALSE;
	idx_watch_all();
	idx.generation++;
	idx_progress(NULL);
	if (idx.dirty)
		idx_save(NULL);
}

static void idx_walk(void)
{
	if (idx.walking)
		return;
	idx.walking = TRUE;
	GTask *t = g_task_new(NULL, NULL, idx_walked, NULL);
	g_task_run_in_thread(t, idx_walk_thread);
	g_object_unref(t);
}

/* The folder's names as they are now, for a folder inotify spoke of. */
static void idx_reread(const char *rel)
{
	GArray *kids = idx_list(rel);
	g_autofree char *abs = idx_abs(rel);
	GStatBuf st;
	g_mutex_lock(&idx.lock);
	SDir *dir = g_hash_table_lookup(idx.dirs, rel);
	if (dir) {
		if (dir->kids)
			idx.entries -= dir->kids->len;
		if (dir->kids)
			g_array_unref(dir->kids);
		dir->kids = kids;
		idx.entries += kids ? kids->len : 0;
		if (g_lstat(abs, &st) == 0)
			dir->mtime = st.st_mtime;
	} else if (kids)
		g_array_unref(kids);
	g_mutex_unlock(&idx.lock);
}

static gboolean idx_on_inotify(gint fd, GIOCondition c, gpointer u)
{
	(void)c; (void)u;
	char buf[8192] __attribute__((aligned(__alignof__(struct inotify_event))));
	gboolean walk = FALSE;
	g_autoptr(GHashTable) reread = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (;;) {
		ssize_t n = read(fd, buf, sizeof buf);
		if (n <= 0)
			break;
		for (char *p = buf; p < buf + n;) {
			struct inotify_event *e = (struct inotify_event *)p;
			p += sizeof *e + e->len;
			if (e->mask & IN_Q_OVERFLOW) {
				walk = TRUE;
				continue;
			}
			if (e->mask & IN_IGNORED) {
				g_hash_table_remove(idx.wds, GINT_TO_POINTER(e->wd));
				idx.watches--;
				continue;
			}
			const char *rel = g_hash_table_lookup(idx.wds, GINT_TO_POINTER(e->wd));
			if (!rel || (e->len && e->name[0] == '.'))
				continue;
			g_hash_table_add(reread, g_strdup(rel));
			/* A new folder: walked into (by the walk, which reads only what changed). */
			if ((e->mask & (IN_CREATE | IN_MOVED_TO)) && (e->mask & IN_ISDIR))
				walk = TRUE;
		}
	}
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, reread);
	while (g_hash_table_iter_next(&it, &k, &v))
		idx_reread(k);
	if (g_hash_table_size(reread))
		idx_changed();
	if (walk)
		idx_walk();
	return G_SOURCE_CONTINUE;
}

/* Start keeping the index: once a session, at the first search. */
static void idx_start(void)
{
	if (idx.started)
		return;
	idx.started = TRUE;
	g_mutex_init(&idx.lock);
	idx.dirs = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, sdir_free);
	idx.wds = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
	idx.fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	/* Half the watches this account may have (the kernel's limit), and no more than 8192. */
	g_autofree char *max = NULL;
	int limit = g_file_get_contents("/proc/sys/fs/inotify/max_user_watches", &max, NULL, NULL) ? atoi(max) : 8192;
	idx.max_watches = CLAMP(limit / 2, 256, 8192);
	if (idx.fd >= 0)
		idx.fd_source = g_unix_fd_add(idx.fd, G_IO_IN, idx_on_inotify, NULL);
	idx_walk();
}

/* ------------------------------------------------- Finding files (a thread) -- */

typedef struct { char *q; guint seq; GPtrArray *folders, *files; } FileQuery;

static void fq_free(gpointer p)
{
	FileQuery *f = p;
	g_free(f->q);
	if (f->folders)
		g_ptr_array_unref(f->folders);
	if (f->files)
		g_ptr_array_unref(f->files);
	g_free(f);
}

/* Does the name have the words of q in it (each, anywhere, any case)? q is lower case,
 * its words split by spaces. */
static gboolean name_has(const char *name, char **words)
{
	for (char **w = words; *w; w++) {
		if (!**w)
			continue;
		gboolean found = FALSE;
		size_t wl = strlen(*w);
		for (const char *p = name; *p && !found; p++)
			found = !g_ascii_strncasecmp(p, *w, wl);
		if (!found)
			return FALSE;
	}
	return TRUE;
}

/* Keep the newest `most`: a small array, kept sorted, newest first. */
static void keep_newest(GPtrArray *a, Hit *h, guint most)
{
	guint i = a->len;
	while (i > 0 && ((Hit *)a->pdata[i - 1])->mtime < h->mtime)
		i--;
	if (i >= most) {
		hit_free(h);
		return;
	}
	g_ptr_array_insert(a, i, h);
	if (a->len > most)
		g_ptr_array_remove_index(a, a->len - 1);
}

static void fq_thread(GTask *t, gpointer s, gpointer d, GCancellable *c)
{
	(void)s; (void)c;
	FileQuery *f = d;
	g_autofree char *low = g_ascii_strdown(f->q, -1);
	g_auto(GStrv) words = g_strsplit(g_strstrip(low), " ", -1);
	f->folders = g_ptr_array_new_with_free_func(hit_free);
	f->files = g_ptr_array_new_with_free_func(hit_free);
	g_mutex_lock(&idx.lock);
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, idx.dirs);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		SDir *dir = v;
		for (guint i = 0; dir->kids && i < dir->kids->len; i++) {
			SEnt *e = &g_array_index(dir->kids, SEnt, i);
			if (!name_has(e->name, words))
				continue;
			GPtrArray *into = e->dir ? f->folders : f->files;
			guint most = sr_most[e->dir ? R_FOLDER : R_FILE];
			if (into->len >= most && ((Hit *)into->pdata[into->len - 1])->mtime >= e->mtime)
				continue;
			Hit *h = g_new0(Hit, 1);
			h->kind = e->dir ? R_FOLDER : R_FILE;
			h->name = g_strdup(e->name);
			h->mtime = e->mtime;
			h->path = *dir->rel ? g_build_filename(g_get_home_dir(), dir->rel, e->name, NULL)
					    : g_build_filename(g_get_home_dir(), e->name, NULL);
			keep_newest(into, h, most);
		}
	}
	g_mutex_unlock(&idx.lock);
	g_task_return_boolean(t, TRUE);
}

/* --------------------------------------------------- Programs and panes -- */

static GPtrArray *sr_programs;   /* Hit: every program there is, found once a minute at most */
static gint64 sr_programs_at;

static char *strip_field_codes(const char *exec)
{
	GString *s = g_string_new("");
	for (const char *p = exec; *p; p++) {
		if (*p == '%' && p[1]) {
			if (p[1] == '%')
				g_string_append_c(s, '%');
			p++;
			continue;
		}
		g_string_append_c(s, *p);
	}
	return g_strstrip(g_string_free(s, FALSE));
}

/* The App Store's catalogue while the programs are found: its line about a program, by
 * name, for one whose launcher says nothing of itself (and the menu's programs). */
static GKeyFile *sr_store_conf;
static char *sr_blurb(const char *name)
{
	return sr_store_conf && name ? g_key_file_get_string(sr_store_conf, name, "blurb", NULL) : NULL;
}

static void sr_add_launcher(const char *path, GKeyFile *k)
{
	const char *g = "Desktop Entry";
	if (g_key_file_get_boolean(k, g, "NoDisplay", NULL) || g_key_file_get_boolean(k, g, "Hidden", NULL))
		return;
	g_autofree char *exec = g_key_file_get_string(k, g, "Exec", NULL);
	g_autofree char *name = g_key_file_get_locale_string(k, g, "Name", NULL, NULL);
	if (!exec || !name)
		return;
	Hit *h = g_new0(Hit, 1);
	h->kind = R_PROGRAM;
	h->name = g_steal_pointer(&name);
	h->cmd = strip_field_codes(exec);
	h->path = g_strdup(path);
	h->icon = g_key_file_get_string(k, g, "Icon", NULL);
	g_autofree char *comment = g_key_file_get_locale_string(k, g, "Comment", NULL, NULL);
	g_autofree char *generic = g_key_file_get_locale_string(k, g, "GenericName", NULL, NULL);
	g_autofree char *keys = g_key_file_get_locale_string(k, g, "Keywords", NULL, NULL);
	g_autofree char *blurb = comment || generic ? NULL : sr_blurb(h->name);
	/* What it is, then (after a separator) the words it's also found by. */
	h->detail = g_strdup_printf("%s\x1f%s %s", comment ? comment : generic ? generic : blurb ? blurb : "",
				    generic ? generic : "", keys ? keys : "");
	g_ptr_array_add(sr_programs, h);
}

static gboolean sr_have_program(const char *name, const char *cmd)
{
	g_autofree char *prog = program_of(cmd);
	for (guint i = 0; i < sr_programs->len; i++) {
		Hit *h = sr_programs->pdata[i];
		g_autofree char *other = program_of(h->cmd);
		/* (Programs run in Terminal, and g4-shell's own, Launchpad and Software Update,
		 * are told apart by their whole command, below.) */
		if (!g_ascii_strcasecmp(h->name, name) ||
		    (prog && other && !strcmp(prog, other) && strcmp(prog, "g4-terminal") && strcmp(prog, "g4-shell")))
			return TRUE;
		/* The very same command (a terminal program too: the menu's Wi-Fi Networks is Wi-Fi). */
		if (h->cmd && !strcmp(h->cmd, cmd))
			return TRUE;
	}
	return FALSE;
}

static void sr_load_programs(void)
{
	gint64 now = g_get_monotonic_time();
	if (sr_programs && now - sr_programs_at < 60 * G_USEC_PER_SEC)
		return;
	sr_programs_at = now;
	if (sr_programs)
		g_ptr_array_unref(sr_programs);
	sr_programs = g_ptr_array_new_with_free_func(hit_free);
	sr_store_conf = g_key_file_new();
	g_autofree char *cached = g_build_filename(g_get_user_cache_dir(), "g4linux", "store.conf", NULL);
	if (!g_key_file_load_from_file(sr_store_conf, cached, G_KEY_FILE_NONE, NULL))
		g_key_file_load_from_file(sr_store_conf, DATA "/shell/store.conf", G_KEY_FILE_NONE, NULL);
	each_launcher(sr_add_launcher);
	/* The menus' programs too (menu.conf, what packages added, the App Store's). */
	g_autoptr(GKeyFile) k = settings("menu.conf");
	add_menu_d(k);
	add_store_apps(k);
	g_auto(GStrv) groups = g_key_file_get_groups(k, NULL);
	for (char **g = groups; g && *g; g++) {
		g_auto(GStrv) keys = g_key_file_get_keys(k, *g, NULL, NULL);
		for (char **n = keys; n && *n; n++) {
			g_autofree char *cmd = g_key_file_get_string(k, *g, *n, NULL);
			g_autofree char *bare = plain_name(*n);
			if (!cmd || sr_have_program(bare, cmd))
				continue;
			Hit *h = g_new0(Hit, 1);
			h->kind = R_PROGRAM;
			h->name = g_strdup(bare);
			h->cmd = g_strdup(cmd);
			g_autofree char *prog = program_of(cmd);
			Known *kn = prog ? known_for(prog, NULL) : NULL;
			/* g4-shell --open NAME (Software Update): its own picture, g4-NAME. */
			const char *open = prog && !strcmp(prog, "g4-shell") ? strstr(cmd, "--open ") : NULL;
			h->icon = open ? g_strdup_printf("g4-%.*s", (int)strcspn(open + 7, " "), open + 7)
				       : g_strdup(kn && kn->icon ? kn->icon : prog ? prog : "program");
			/* What it is (the App Store's line, if it has one); found by its whole menu
			 * name too ("Geany (code)") and its submenu's. */
			g_autofree char *blurb = sr_blurb(bare);
			h->detail = g_strdup_printf("%s\x1f%s %s", blurb ? blurb : "", *n, *g);
			g_ptr_array_add(sr_programs, h);
		}
	}
	/* Launchpad: g4-shell's own, found as the Mac's is (it isn't in its own grid). */
	if (!sr_have_program("Launchpad", "g4-shell --open launchpad")) {
		Hit *h = g_new0(Hit, 1);
		h->kind = R_PROGRAM;
		h->name = g_strdup("Launchpad");
		h->cmd = g_strdup("g4-shell --open launchpad");
		h->icon = g_strdup("launchpad");
		h->detail = g_strdup("Every program, in a grid\x1f" "applications programs apps all grid");
		g_ptr_array_add(sr_programs, h);
	}
	g_clear_pointer(&sr_store_conf, g_key_file_unref);
}

/* System Settings' panes (apps/settings/main.c's table: keep the two in step). */
static const struct { const char *id, *name, *icon; double r, g, b; const char *words; } sr_panes[] = {
	{"desktop", "Desktop & Dock", "preferences-desktop-wallpaper-symbolic", .22, .62, .96,
	 "wallpaper background picture dock icons magnification style glass shade effects shadows genie cube wobbly compositor"},
	{"lock", "Lock Screen", "system-lock-screen-symbolic", .26, .27, .32, "screen saver password lock lid"},
	{"users", "Users & Login", "avatar-default-symbolic", .36, .52, .96, "account picture name password automatic login"},
	{"update", "Software Update", "software-update-available-symbolic", .50, .51, .56, "version release update upgrade about"},
	{"wifi", "Wi-Fi", "network-wireless-symbolic", .08, .48, .96, "network internet wireless airport join"},
	{"sound", "Sound", "audio-volume-high-symbolic", .96, .26, .36, "volume mute speakers headphones output alert beep"},
	{"keyboard", "Keyboard & Trackpad", "input-keyboard-symbolic", .52, .53, .58,
	 "layout key repeat delay trackpad touchpad tap click tracking speed scrolling natural mouse"},
	{"displays", "Displays", "video-display-symbolic", .16, .56, .96,
	 "screen resolution monitor external projector mirror arrange brightness night tint refresh"},
	{"energy", "Energy Saver", "battery-level-80-symbolic", .20, .74, .30, "battery power adapter processor speed display sleep performance"},
	{"datetime", "Date & Time", "preferences-system-time-symbolic", .62, .42, .92, "clock time zone 24-hour network time chrony date"},
};

/* Letters and digits only, in lower case: "Wi-Fi" is "wifi", "Date & Time" "datetime". */
static char *squash(const char *s)
{
	GString *o = g_string_new("");
	for (const char *p = s; *p; p++)
		if (g_ascii_isalnum(*p) || (guchar)*p >= 0x80)
			g_string_append_c(o, g_ascii_tolower(*p));
	return g_string_free(o, FALSE);
}

/* How well a name matches: 3 it starts with it, 2 a word in it does, 1 it's in it
 * (counting only letters and digits, so "wifi" finds Wi-Fi). */
static int name_score(const char *name, const char *low)
{
	size_t n = strlen(low);
	if (!n)
		return 0;
	if (!g_ascii_strncasecmp(name, low, n))
		return 3;
	for (const char *p = name; *p; p++)
		if ((p == name || !g_ascii_isalnum(p[-1])) && !g_ascii_strncasecmp(p, low, n))
			return 2;
	for (const char *p = name; *p; p++)
		if (!g_ascii_strncasecmp(p, low, n))
			return 1;
	g_autofree char *a = squash(name), *b = squash(low);
	if (!*b)
		return 0;
	if (g_str_has_prefix(a, b))
		return 3;
	return strstr(a, b) ? 1 : 0;
}

static int by_score(gconstpointer a, gconstpointer b)
{
	const Hit *x = *(Hit *const *)a, *y = *(Hit *const *)b;
	return x->score != y->score ? y->score - x->score : g_utf8_collate(x->name, y->name);
}

/* A program run in Terminal (a menu's htop, say), not one of its own. */
static gboolean sr_in_terminal(const Hit *h)
{
	g_autofree char *p = program_of(h->cmd);
	return p && (!strcmp(p, "g4-terminal") || !strcmp(p, "xfce4-terminal"));
}

/* Programs: the best match first; as good a match, a launcher's (in Applications) before
 * a menu's, and a program of its own before one run in Terminal: Activity Monitor before
 * a menu's "Activity" (htop); then by name. */
static int by_program(gconstpointer a, gconstpointer b)
{
	const Hit *x = *(Hit *const *)a, *y = *(Hit *const *)b;
	if (x->score != y->score)
		return y->score - x->score;
	int rx = (x->path ? 2 : 0) + !sr_in_terminal(x), ry = (y->path ? 2 : 0) + !sr_in_terminal(y);
	return rx != ry ? ry - rx : g_utf8_collate(x->name, y->name);
}

/* ------------------------------------------------ Sums and conversions -- */

typedef struct { const char *p; gboolean bad; } Calc;

static double calc_sum(Calc *c);
static void calc_space(Calc *c) { while (*c->p == ' ') c->p++; }

static double calc_atom(Calc *c)
{
	calc_space(c);
	const char *p = c->p;
	if (*p == '(') {
		c->p++;
		double v = calc_sum(c);
		calc_space(c);
		if (*c->p == ')')
			c->p++;
		else
			c->bad = TRUE;
		return v;
	}
	if (*p == '-' || *p == '+') {
		c->p++;
		double v = calc_atom(c);
		return *p == '-' ? -v : v;
	}
	if (g_ascii_isdigit(*p) || *p == '.') {
		char *end;
		double v = g_ascii_strtod(p, &end);
		if (end == p)
			c->bad = TRUE;
		c->p = end;
		return v;
	}
	static const struct { const char *name; double (*fn)(double); } fns[] = {
		{"sqrt", sqrt}, {"sin", sin}, {"cos", cos}, {"tan", tan}, {"ln", log}, {"log", log10}, {"abs", fabs},
		{"exp", exp}};
	for (guint i = 0; i < G_N_ELEMENTS(fns); i++) {
		size_t n = strlen(fns[i].name);
		if (!g_ascii_strncasecmp(p, fns[i].name, n) && !g_ascii_isalpha(p[n])) {
			c->p += n;
			return fns[i].fn(calc_atom(c));
		}
	}
	if (!g_ascii_strncasecmp(p, "pi", 2) && !g_ascii_isalpha(p[2])) {
		c->p += 2;
		return G_PI;
	}
	if (!g_ascii_strncasecmp(p, "π", strlen("π"))) {
		c->p += strlen("π");
		return G_PI;
	}
	if ((*p == 'e' || *p == 'E') && !g_ascii_isalpha(p[1])) {
		c->p++;
		return G_E;
	}
	c->bad = TRUE;
	return 0;
}

static double calc_power(Calc *c)
{
	double v = calc_atom(c);
	calc_space(c);
	if (*c->p == '^' || (c->p[0] == '*' && c->p[1] == '*')) {
		c->p += *c->p == '^' ? 1 : 2;
		return pow(v, calc_power(c));
	}
	if (*c->p == '%') {        /* "15%": a hundredth */
		c->p++;
		v /= 100;
	}
	return v;
}

static double calc_product(Calc *c)
{
	double v = calc_power(c);
	for (;;) {
		calc_space(c);
		const char *p = c->p;
		if (*p == '*' && p[1] != '*') { c->p++; v *= calc_power(c); }
		else if (*p == '/') { c->p++; v /= calc_power(c); }
		else if (!strncmp(p, "×", strlen("×"))) { c->p += strlen("×"); v *= calc_power(c); }
		else if (!strncmp(p, "÷", strlen("÷"))) { c->p += strlen("÷"); v /= calc_power(c); }
		else if (*p == 'x' && p[1] == ' ') { c->p++; v *= calc_power(c); }
		else return v;
	}
}

static double calc_sum(Calc *c)
{
	double v = calc_product(c);
	for (;;) {
		calc_space(c);
		if (*c->p == '+') { c->p++; v += calc_product(c); }
		else if (*c->p == '-') { c->p++; v -= calc_product(c); }
		else return v;
	}
}

/* A number to show: up to ten figures, no exponent for ordinary sizes, no trailing 0s. */
static char *fmt_number(double v, int figures)
{
	if (v == 0)
		return g_strdup("0");
	if (fabs(v) >= 1e15 || fabs(v) < 1e-6)
		return g_strdup_printf("%.*g", figures, v);
	int whole = (int)floor(log10(fabs(v))) + 1;
	int dec = CLAMP(figures - whole, 0, 12);
	char *s = g_strdup_printf("%.*f", dec, v);
	if (strchr(s, '.')) {
		char *e = s + strlen(s) - 1;
		while (*e == '0')
			*e-- = 0;
		if (*e == '.')
			*e = 0;
	}
	if (!strcmp(s, "-0")) {
		g_free(s);
		s = g_strdup("0");
	}
	return s;
}

/* A sum: only if it is one (an operator, or a function), and all of it makes sense. */
static char *calc(const char *q)
{
	gboolean op = FALSE, digit = FALSE;
	for (const char *p = q; *p; p++) {
		op |= strchr("+-*/^%()", *p) != NULL;
		digit |= g_ascii_isdigit(*p);
	}
	op |= strstr(q, "×") || strstr(q, "÷") || strstr(q, "sqrt") || strstr(q, "pi") || strstr(q, "sin") || strstr(q, "cos") ||
	      strstr(q, "log") || strstr(q, "ln");
	if (!op || (!digit && !strstr(q, "pi")))
		return NULL;
	Calc c = {q, FALSE};
	double v = calc_sum(&c);
	calc_space(&c);
	if (c.bad || *c.p || isnan(v) || isinf(v))
		return NULL;
	return fmt_number(v, 10);
}

enum { U_LEN, U_MASS, U_VOL, U_TEMP, U_SPEED, U_DATA, U_TIME, U_AREA };
static const struct { const char *names; int cat; double k; const char *show; } units[] = {
	{"mm|millimetre|millimetres|millimeter|millimeters", U_LEN, .001, "mm"},
	{"cm|centimetre|centimetres|centimeter|centimeters", U_LEN, .01, "cm"},
	{"m|metre|metres|meter|meters", U_LEN, 1, "m"},
	{"km|kilometre|kilometres|kilometer|kilometers|kms", U_LEN, 1000, "km"},
	{"in|inch|inches|\"", U_LEN, .0254, "in"},
	{"ft|foot|feet|'", U_LEN, .3048, "ft"},
	{"yd|yard|yards", U_LEN, .9144, "yd"},
	{"mi|mile|miles", U_LEN, 1609.344, "miles"},
	{"nmi|nautical mile|nautical miles", U_LEN, 1852, "nautical miles"},
	{"mg|milligram|milligrams", U_MASS, .001, "mg"},
	{"g|gram|grams|gramme|grammes", U_MASS, 1, "g"},
	{"kg|kilo|kilos|kilogram|kilograms", U_MASS, 1000, "kg"},
	{"t|tonne|tonnes", U_MASS, 1e6, "tonnes"},
	{"oz|ounce|ounces", U_MASS, 28.349523125, "oz"},
	{"lb|lbs|pound|pounds", U_MASS, 453.59237, "lb"},
	{"st|stone|stones", U_MASS, 6350.29318, "stone"},
	{"ml|millilitre|millilitres|milliliter|milliliters", U_VOL, .001, "ml"},
	{"l|litre|litres|liter|liters", U_VOL, 1, "litres"},
	{"tsp|teaspoon|teaspoons", U_VOL, .005, "tsp"},
	{"tbsp|tablespoon|tablespoons", U_VOL, .015, "tbsp"},
	{"cup|cups", U_VOL, .25, "cups"},
	{"pt|pint|pints", U_VOL, .56826125, "pints"},
	{"gal|gallon|gallons", U_VOL, 4.54609, "gallons"},
	{"us gal|us gallon|us gallons", U_VOL, 3.785411784, "US gallons"},
	{"floz|fl oz|fluid ounce|fluid ounces", U_VOL, .0284130625, "fl oz"},
	{"c|°c|celsius|centigrade|degc", U_TEMP, 0, "°C"},
	{"f|°f|fahrenheit|degf", U_TEMP, 1, "°F"},
	{"k|kelvin", U_TEMP, 2, "K"},
	{"kph|km/h|kmh|kmph", U_SPEED, 1 / 3.6, "km/h"},
	{"mph", U_SPEED, .44704, "mph"},
	{"m/s|mps", U_SPEED, 1, "m/s"},
	{"kn|knot|knots", U_SPEED, 1852 / 3600.0, "knots"},
	{"b|byte|bytes", U_DATA, 1, "bytes"},
	{"kb|kilobyte|kilobytes", U_DATA, 1e3, "KB"},
	{"mb|megabyte|megabytes", U_DATA, 1e6, "MB"},
	{"gb|gigabyte|gigabytes", U_DATA, 1e9, "GB"},
	{"tb|terabyte|terabytes", U_DATA, 1e12, "TB"},
	{"kib", U_DATA, 1024, "KiB"},
	{"mib", U_DATA, 1048576, "MiB"},
	{"gib", U_DATA, 1073741824, "GiB"},
	{"s|sec|secs|second|seconds", U_TIME, 1, "seconds"},
	{"min|mins|minute|minutes", U_TIME, 60, "minutes"},
	{"h|hr|hrs|hour|hours", U_TIME, 3600, "hours"},
	{"day|days", U_TIME, 86400, "days"},
	{"week|weeks|wk", U_TIME, 604800, "weeks"},
	{"m2|m²|sq m|square metre|square metres|square meters", U_AREA, 1, "m²"},
	{"km2|km²|sq km|square kilometres", U_AREA, 1e6, "km²"},
	{"ha|hectare|hectares", U_AREA, 1e4, "hectares"},
	{"acre|acres", U_AREA, 4046.8564224, "acres"},
	{"sq ft|ft2|ft²|square feet|square foot", U_AREA, .09290304, "sq ft"},
};

static int unit_find(const char *s)
{
	g_autofree char *low = g_utf8_strdown(s, -1);
	g_strstrip(low);
	for (guint i = 0; i < G_N_ELEMENTS(units); i++) {
		g_auto(GStrv) names = g_strsplit(units[i].names, "|", -1);
		for (char **n = names; *n; n++)
			if (!strcmp(*n, low))
				return i;
	}
	return -1;
}

/* "10 km in miles": the answer, or NULL. */
static char *convert(const char *q, char **answer)
{
	g_autofree char *low = g_utf8_strdown(q, -1);
	char *end;
	double v = g_ascii_strtod(low, &end);
	if (end == low)
		return NULL;
	const char *seps[] = {" in ", " to ", " into ", " as ", " = ", " -> "};
	char *at = NULL;
	size_t sl = 0;
	for (guint i = 0; i < G_N_ELEMENTS(seps) && !at; i++)
		if ((at = strstr(end, seps[i])))
			sl = strlen(seps[i]);
	if (!at)
		return NULL;
	g_autofree char *from = g_strndup(end, at - end);
	int a = unit_find(from), b = unit_find(at + sl);
	if (a < 0 || b < 0 || units[a].cat != units[b].cat)
		return NULL;
	double out;
	if (units[a].cat == U_TEMP) {
		double c = units[a].k == 0 ? v : units[a].k == 1 ? (v - 32) * 5 / 9 : v - 273.15;
		out = units[b].k == 0 ? c : units[b].k == 1 ? c * 9 / 5 + 32 : c + 273.15;
	} else
		out = v * units[a].k / units[b].k;
	g_autofree char *x = fmt_number(v, 10), *y = fmt_number(out, 6);
	*answer = g_strdup(y);
	return g_strdup_printf("%s %s = %s %s", x, units[a].show, y, units[b].show);
}

/* ------------------------------------------------------------ The window -- */

static struct {
	GtkWidget *win, *entry, *list, *glass_area;
	cairo_surface_t *glass;          /* the frosted wallpaper behind the whole window */
	GPtrArray *hits;                 /* Hit, in the order shown */
	GArray *rows;                    /* per row: index into hits, or -1 - kind for a heading */
	int sel, top;                    /* the chosen row; the first row shown */
	gboolean moved;                  /* the row was chosen (keys, a click), not just the first */
	guint seq, files_timer, gen_seen;
	FileQuery *files;                /* the last files found, for this text */
	int w, x, y;
	GHashTable *icons;               /* "name@size" -> cairo_surface_t */
	cairo_surface_t *preview;        /* a picture of the chosen file, if it has one */
	char *preview_for;
} sr;

/* A word's meaning, from g4-define (see def_ask, further on). */
static struct {
	char *q;                         /* the text the answer is for */
	char *word, *ipa, **meanings;    /* "PART<tab>DEFINITION"; NULL word: not found */
	char *asking;                    /* the text being asked about */
	guint timer;
	gboolean none;                   /* no Dictionary here (g4-define missing, or exit 3) */
	int have;                        /* g4-define there: 1, 0, or not looked yet (-1) */
} def = {.have = -1};

static void sr_close(void);

static cairo_surface_t *sr_icon(const char *name, GIcon *gicon, int size)
{
	g_autofree char *key = g_strdup_printf("%s@%d", name ? name : "", size);
	if (gicon) {
		g_autofree char *s = g_icon_to_string(gicon);
		g_free(key);
		key = g_strdup_printf("%s@%d", s ? s : "?", size);
	}
	cairo_surface_t *s = g_hash_table_lookup(sr.icons, key);
	if (s)
		return s;
	GdkPixbuf *p = NULL;
	if (gicon) {
		GtkIconInfo *ii = gtk_icon_theme_lookup_by_gicon(gtk_icon_theme_get_default(), gicon, size, GTK_ICON_LOOKUP_FORCE_SIZE);
		if (ii) {
			p = gtk_icon_info_load_icon(ii, NULL);
			g_object_unref(ii);
		}
	}
	if (!p && name) {
		cairo_surface_t *big = icon_named(name);
		if (big) {
			s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
			cairo_t *cr = cairo_create(s);
			cairo_scale(cr, (double)size / ICON_SRC, (double)size / ICON_SRC);
			cairo_set_source_surface(cr, big, 0, 0);
			cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
			cairo_paint(cr);
			cairo_destroy(cr);
			cairo_surface_destroy(big);
		}
	}
	if (p) {
		s = gdk_cairo_surface_create_from_pixbuf(p, 1, NULL);
		g_object_unref(p);
	}
	if (!s)
		s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
	g_hash_table_insert(sr.icons, g_steal_pointer(&key), s);
	return s;
}

/* A pane's picture, as System Settings draws it: its symbol, white, on its colour. */
static void sr_pane_tile(cairo_t *cr, Hit *h, double x, double y, double size)
{
	rounded(cr, x, y, size, size, size * .22);
	cairo_set_source_rgb(cr, h->r, h->g, h->b);
	cairo_fill(cr);
	int in = (int)(size * .62);
	GtkIconInfo *ii = gtk_icon_theme_lookup_icon(gtk_icon_theme_get_default(), h->icon, in, GTK_ICON_LOOKUP_FORCE_SIZE);
	if (!ii)
		return;
	GdkRGBA white = {1, 1, 1, 1};
	GdkPixbuf *p = gtk_icon_info_load_symbolic(ii, &white, NULL, NULL, NULL, NULL, NULL);
	g_object_unref(ii);
	if (!p)
		return;
	gdk_cairo_set_source_pixbuf(cr, p, x + (size - gdk_pixbuf_get_width(p)) / 2, y + (size - gdk_pixbuf_get_height(p)) / 2);
	cairo_paint(cr);
	g_object_unref(p);
}

/* A globe, for the web. */
static void sr_globe(cairo_t *cr, double cx, double cy, double r, double alpha)
{
	cairo_new_path(cr);         /* (not joined to whatever was drawn before it) */
	cairo_set_line_width(cr, MAX(1, r / 9));
	set_accent(cr, alpha);
	cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
	cairo_stroke(cr);
	cairo_save(cr);
	cairo_translate(cr, cx, cy);
	cairo_scale(cr, .45, 1);
	cairo_new_sub_path(cr);
	cairo_arc(cr, 0, 0, r, 0, 2 * G_PI);
	cairo_restore(cr);
	cairo_stroke(cr);
	cairo_move_to(cr, cx - r, cy);
	cairo_line_to(cr, cx + r, cy);
	cairo_move_to(cr, cx - r * .86, cy - r * .5);
	cairo_line_to(cr, cx + r * .86, cy - r * .5);
	cairo_move_to(cr, cx - r * .86, cy + r * .5);
	cairo_line_to(cr, cx + r * .86, cy + r * .5);
	cairo_stroke(cr);
}

/* A file's icon: its kind's, from the icon theme. */
static GIcon *sr_file_gicon(Hit *h)
{
	if (h->kind == R_FOLDER)
		return g_themed_icon_new("folder");
	g_autofree char *type = g_content_type_guess(h->name, NULL, 0, NULL);
	return g_content_type_get_icon(type);
}

static void sr_draw_icon(cairo_t *cr, Hit *h, double x, double y, int size)
{
	if (h->kind == R_PANE) {
		sr_pane_tile(cr, h, x, y, size);
		return;
	}
	if (h->kind == R_WEB) {
		sr_globe(cr, x + size / 2.0, y + size / 2.0, size * .42, 1);
		return;
	}
	if (h->kind == R_CALC || h->kind == R_CONVERT) {
		rounded(cr, x, y, size, size, size * .22);
		cairo_set_source_rgb(cr, .36, .37, .41);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		double u = size / 16.0;
		if (h->kind == R_CALC) {
			for (int i = 0; i < 4; i++)
				for (int j = 0; j < 3; j++) {
					cairo_rectangle(cr, x + u * (3 + j * 3.6), y + u * (3 + i * 2.8), u * 2.6, u * 1.8);
					cairo_fill(cr);
				}
		} else {
			cairo_set_line_width(cr, u * 1.4);
			cairo_move_to(cr, x + u * 3, y + u * 6);
			cairo_line_to(cr, x + u * 13, y + u * 6);
			cairo_line_to(cr, x + u * 10.5, y + u * 3.5);
			cairo_move_to(cr, x + u * 13, y + u * 10);
			cairo_line_to(cr, x + u * 3, y + u * 10);
			cairo_line_to(cr, x + u * 5.5, y + u * 12.5);
			cairo_stroke(cr);
		}
		return;
	}
	cairo_surface_t *s;
	if (h->kind == R_FILE || h->kind == R_FOLDER) {
		g_autoptr(GIcon) gi = sr_file_gicon(h);
		s = sr_icon(NULL, gi, size);
	} else
		s = sr_icon(h->icon ? h->icon : "program", NULL, size);
	cairo_save(cr);
	double k = (double)size / MAX(1, cairo_image_surface_get_width(s));
	cairo_translate(cr, x, y);
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, s, 0, 0);
	cairo_paint(cr);
	cairo_restore(cr);
}

/* ---- The list ---- */

static int sr_rows_shown(void) { return SR_LIST_H / SR_ROW; }

static int sr_row_y(int row)
{
	int y = 6;
	for (int i = sr.top; i < row && i < (int)sr.rows->len; i++)
		y += g_array_index(sr.rows, int, i) < 0 ? SR_HEAD : SR_ROW;
	return y;
}

static void sr_keep_in_view(void)
{
	if (sr.sel < 0)
		return;
	if (sr.sel < sr.top)
		sr.top = sr.sel;
	/* The heading above the first of a group, when it's chosen, shows too. */
	if (sr.top > 0 && sr.top == sr.sel && g_array_index(sr.rows, int, sr.top - 1) < 0)
		sr.top--;
	while (sr.top < sr.sel && sr_row_y(sr.sel + 1) > SR_LIST_H - 4)
		sr.top++;
}

static PangoLayout *sr_text(GtkWidget *w, const char *text, const char *font, int width)
{
	PangoLayout *l = gtk_widget_create_pango_layout(w, text);
	PangoFontDescription *f = pango_font_description_from_string(font);
	pango_layout_set_font_description(l, f);
	pango_font_description_free(f);
	if (width > 0) {
		pango_layout_set_width(l, width * PANGO_SCALE);
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	}
	return l;
}

static void sr_show(cairo_t *cr, PangoLayout *l, double x, double y, double r, double g, double b, double a)
{
	if (look_dark && r < .5 && fabs(r - g) < .05 && fabs(g - b) < .05) {   /* (a dark grey's words: light in Dark) */
		r = g = .93 - r * .3;
		b = r + .01;
	}
	cairo_set_source_rgba(cr, r, g, b, a);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
}

/* "Today, 19.42", "Yesterday, 08.03", "12 December 2026". */
static char *sr_when(gint64 t)
{
	g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(t);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	if (!d)
		return g_strdup("");
	int days = g_date_time_get_day_of_year(now) - g_date_time_get_day_of_year(d);
	gboolean same_year = g_date_time_get_year(now) == g_date_time_get_year(d);
	if (same_year && days == 0)
		return g_date_time_format(d, "Today, %H.%M");
	if (same_year && days == 1)
		return g_date_time_format(d, "Yesterday, %H.%M");
	return g_date_time_format(d, "%-d %B %Y, %H.%M");
}

/* The chosen file's own picture (from Files' thumbnails, or made now for a small
 * picture), for the preview. */
static void sr_load_preview(Hit *h)
{
	if (!h || !h->path || h->kind != R_FILE) {
		g_clear_pointer(&sr.preview, cairo_surface_destroy);
		g_clear_pointer(&sr.preview_for, g_free);
		return;
	}
	if (!g_strcmp0(sr.preview_for, h->path))
		return;
	g_clear_pointer(&sr.preview, cairo_surface_destroy);
	g_free(sr.preview_for);
	sr.preview_for = g_strdup(h->path);
	g_autofree char *type = g_content_type_guess(h->name, NULL, 0, NULL);
	if (!g_str_has_prefix(type, "image/"))
		return;
	g_autofree char *uri = g_filename_to_uri(h->path, NULL, NULL);
	g_autofree char *md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);
	g_autofree char *name = g_strconcat(md5, ".png", NULL);
	const char *sizes[] = {"large", "normal"};
	GdkPixbuf *p = NULL;
	for (int i = 0; i < 2 && !p; i++) {
		g_autofree char *f = g_build_filename(g_get_user_cache_dir(), "thumbnails", sizes[i], name, NULL);
		p = gdk_pixbuf_new_from_file(f, NULL);
	}
	GStatBuf st;
	/* No thumbnail yet: a small picture is quick enough to read now (under a megabyte). */
	if (!p && g_stat(h->path, &st) == 0 && st.st_size < 1 << 20)
		p = gdk_pixbuf_new_from_file_at_scale(h->path, 200, 160, TRUE, NULL);
	if (p) {
		sr.preview = gdk_cairo_surface_create_from_pixbuf(p, 1, NULL);
		g_object_unref(p);
	}
}

static void sr_draw_preview(GtkWidget *w, cairo_t *cr, Hit *h, double x0, double width)
{
	double cx = x0 + width / 2;
	if (!h) {
		PangoLayout *l = sr_text(w, "No Results", "Inter 15", 0);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		sr_show(cr, l, cx - lw / 2.0, SR_LIST_H / 2.0 - lh, 0, 0, 0, .35);
		return;
	}
	double y = 34;
	if (h->kind == R_CALC || h->kind == R_CONVERT) {
		const char *q = gtk_entry_get_text(GTK_ENTRY(sr.entry));
		PangoLayout *l = sr_text(w, h->kind == R_CALC ? q : h->name, "Inter 13", (int)width - 40);
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
		sr_show(cr, l, x0 + 20, y + 30, 0, 0, 0, .55);
		g_autofree char *big = g_strdup_printf("= %s", h->cmd);
		l = sr_text(w, big, "Inter Light 30", (int)width - 40);
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
		sr_show(cr, l, x0 + 20, y + 58, .11, .11, .12, 1);
		l = sr_text(w, "Press Return to copy the answer.", "Inter 11", (int)width - 40);
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
		sr_show(cr, l, x0 + 20, y + 120, 0, 0, 0, .4);
		return;
	}
	if (h->kind == R_DEFINE) {
		/* The word, how it's said, and each meaning under its part of speech. */
		g_auto(GStrv) lines = g_strsplit(h->detail ? h->detail : "", "\n", -1);
		PangoLayout *l = sr_text(w, h->cmd, "Inter SemiBold 22", (int)width - 40);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);   /* (before it's shown: sr_show lets it go) */
		sr_show(cr, l, x0 + 22, y - 6, .11, .11, .12, 1);
		y += lh - 2;
		if (lines[0] && *lines[0]) {
			l = sr_text(w, lines[0], "Inter 12", (int)width - 40);
			sr_show(cr, l, x0 + 22, y, 0, 0, 0, .5);
			y += 24;
		}
		for (int i = 1; lines[0] && lines[i] && y < SR_LIST_H - 40; i++) {
			g_auto(GStrv) pd = g_strsplit(lines[i], "\t", 2);
			if (!pd[0] || !pd[1])
				continue;
			l = sr_text(w, pd[0], "Inter Italic 11", (int)width - 40);
			sr_show(cr, l, x0 + 22, y, 0, 0, 0, .5);
			y += 16;
			l = sr_text(w, pd[1], "Inter 12", (int)width - 44);
			pango_layout_set_height(l, -3);   /* (three lines at most) */
			pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
			pango_layout_get_pixel_size(l, &lw, &lh);
			sr_show(cr, l, x0 + 22, y, .11, .11, .12, 1);
			y += lh + 10;
		}
		l = sr_text(w, "Press Return to look it up in Dictionary.", "Inter 11", (int)width - 40);
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
		sr_show(cr, l, x0 + 20, SR_LIST_H - 26, 0, 0, 0, .4);
		return;
	}
	/* A picture, its name, what it is, and when. */
	if (sr.preview && h->kind == R_FILE) {
		double pw = cairo_image_surface_get_width(sr.preview), ph = cairo_image_surface_get_height(sr.preview);
		double k = MIN(1, MIN((width - 80) / pw, 150 / ph));
		cairo_save(cr);
		cairo_translate(cr, cx - pw * k / 2, y + (150 - ph * k) / 2);
		cairo_scale(cr, k, k);
		cairo_rectangle(cr, 0, 0, pw, ph);
		cairo_set_source_surface(cr, sr.preview, 0, 0);
		cairo_fill(cr);
		cairo_restore(cr);
	} else
		sr_draw_icon(cr, h, cx - 64, y + 11, 128);
	y += 168;
	PangoLayout *l = sr_text(w, h->name, "Inter SemiBold 15", (int)width - 40);
	pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
	sr_show(cr, l, x0 + 20, y, .11, .11, .12, 1);
	y += 24;
	if (h->kind == R_PROGRAM) {
		/* A program as Spotlight shows an application: what it is, a line about it (its
		 * launcher's, else the App Store's), and where it lives. Never its command. */
		const char *sep = h->detail ? strchr(h->detail, '\x1f') : NULL;
		g_autofree char *about = sep && sep != h->detail ? g_strndup(h->detail, sep - h->detail)
				       : sr_in_terminal(h) ? g_strdup("A program that runs in Terminal.") : NULL;
		l = sr_text(w, "Application", "Inter 12", (int)width - 40);
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
		sr_show(cr, l, x0 + 20, y, 0, 0, 0, .55);
		y += 26;
		int lw, lh;
		if (about && *about) {
			l = sr_text(w, about, "Inter 12", (int)width - 56);
			pango_layout_set_height(l, -3);   /* (three lines at most) */
			pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
			pango_layout_get_pixel_size(l, &lw, &lh);
			sr_show(cr, l, x0 + 28, y, .11, .11, .12, .85);
			y += lh + 14;
		}
		cairo_set_source_rgba(cr, look_dark, look_dark, look_dark, look_dark ? .14 : .1);
		cairo_rectangle(cr, x0 + 36, y, width - 72, 1);
		cairo_fill(cr);
		y += 10;
		l = sr_text(w, "Where", "Inter 11", 0);
		pango_layout_get_pixel_size(l, &lw, &lh);
		sr_show(cr, l, cx - 6 - lw, y, 0, 0, 0, .45);
		l = sr_text(w, !h->path ? "Programs menu" : strstr(h->path, "/Utilities/") ? "Utilities" : "Applications",
			    "Inter 11", (int)width / 2 - 30);
		sr_show(cr, l, cx + 6, y, .11, .11, .12, .9);
		return;
	}
	g_autofree char *kind = NULL, *more = NULL;
	if (h->kind == R_PANE) {
		kind = g_strdup("System Settings");
		more = g_strdup(h->detail);
	} else if (h->kind == R_WEB) {
		kind = g_strdup("DuckDuckGo, in the browser");
	} else {
		g_autofree char *type = h->kind == R_FOLDER ? g_strdup("inode/directory") : g_content_type_guess(h->name, NULL, 0, NULL);
		g_autofree char *desc = g_content_type_get_description(type);
		GStatBuf st;
		g_autofree char *size = h->kind == R_FILE && g_stat(h->path, &st) == 0 ? g_format_size(st.st_size) : NULL;
		kind = size ? g_strdup_printf("%s, %s", desc, size) : g_strdup(desc);
		g_autofree char *when = sr_when(h->mtime);
		g_autofree char *dir = g_path_get_dirname(h->path);
		const char *home = g_get_home_dir();
		g_autofree char *shown = g_str_has_prefix(dir, home) ? g_strconcat("Home", dir + strlen(home), NULL) : g_strdup(dir);
		more = g_strdup_printf("Modified %s\n%s", when, shown);
	}
	l = sr_text(w, kind, "Inter 12", (int)width - 40);
	pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
	sr_show(cr, l, x0 + 20, y, 0, 0, 0, .55);
	y += 22;
	if (more && *more) {
		l = sr_text(w, more, "Inter 11", (int)width - 50);
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_MIDDLE);
		pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
		sr_show(cr, l, x0 + 25, y, 0, 0, 0, .42);
	}
}

static gboolean sr_list_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	int W = gtk_widget_get_allocated_width(w);
	/* A hairline between the field and the results, and between the list and the preview. */
	set_look(cr, 0x000000, 0xffffff, .10);
	cairo_rectangle(cr, 0, 0, W, 1);
	cairo_rectangle(cr, SR_LIST_W, 1, 1, SR_LIST_H);
	cairo_fill(cr);
	set_look(cr, 0xffffff, 0x000000, look_dark ? .20 : .35);
	cairo_rectangle(cr, SR_LIST_W + 1, 1, W - SR_LIST_W - 1, SR_LIST_H);
	cairo_fill(cr);
	double y = 6;
	for (int i = sr.top; i < (int)sr.rows->len && y < SR_LIST_H; i++) {
		int r = g_array_index(sr.rows, int, i);
		if (r < 0) {
			g_autofree char *up = g_utf8_strup(sr_heads[-1 - r], -1);
			PangoLayout *l = sr_text(w, up, "Inter SemiBold 8", SR_LIST_W - 20);
			pango_layout_set_spacing(l, 0);
			sr_show(cr, l, 14, y + 5, 0, 0, 0, .45);
			y += SR_HEAD;
			continue;
		}
		Hit *h = sr.hits->pdata[r];
		gboolean on = i == sr.sel;
		if (on) {
			cairo_rectangle(cr, 0, y, SR_LIST_W, SR_ROW);
			set_accent(cr, 1);
			cairo_fill(cr);
		}
		sr_draw_icon(cr, h, 14, y + 3, 16);
		g_autofree char *shown = h->kind == R_WEB ? g_strdup_printf("Search the Web for “%s”", h->cmd) : g_strdup(h->name);
		PangoLayout *l = sr_text(w, shown, "Inter 10", SR_LIST_W - 50);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		if (on)
			sr_show(cr, l, 38, y + (SR_ROW - lh) / 2.0, 1, 1, 1, 1);
		else
			sr_show(cr, l, 38, y + (SR_ROW - lh) / 2.0, .11, .11, .12, 1);
		y += SR_ROW;
	}
	Hit *chosen = sr.sel >= 0 && sr.sel < (int)sr.rows->len && g_array_index(sr.rows, int, sr.sel) >= 0
		? sr.hits->pdata[g_array_index(sr.rows, int, sr.sel)] : NULL;
	sr_load_preview(chosen);
	sr_draw_preview(w, cr, chosen, SR_LIST_W + 1, W - SR_LIST_W - 1);
	return TRUE;
}

/* ---- What the text finds ---- */

static void sr_add(GPtrArray *into, int kind, const char *name, const char *detail, const char *cmd, const char *icon, int score)
{
	Hit *h = g_new0(Hit, 1);
	h->kind = kind;
	h->name = g_strdup(name);
	h->detail = g_strdup(detail);
	h->cmd = g_strdup(cmd);
	h->icon = g_strdup(icon);
	h->score = score;
	g_ptr_array_add(into, h);
}

static Hit *hit_copy(Hit *h)
{
	Hit *c = g_new0(Hit, 1);
	*c = *h;
	c->name = g_strdup(h->name);
	c->detail = g_strdup(h->detail);
	c->cmd = g_strdup(h->cmd);
	c->path = g_strdup(h->path);
	c->icon = g_strdup(h->icon);
	return c;
}

static void sr_build(void)
{
	const char *q = gtk_entry_get_text(GTK_ENTRY(sr.entry));
	g_autofree char *trimmed = g_strstrip(g_strdup(q));
	g_autofree char *low = g_ascii_strdown(trimmed, -1);
	GPtrArray *groups[R_KINDS];
	for (int i = 0; i < R_KINDS; i++)
		groups[i] = g_ptr_array_new_with_free_func(hit_free);
	if (*trimmed) {
		g_autofree char *sum = calc(trimmed);
		if (sum)
			sr_add(groups[R_CALC], R_CALC, trimmed, NULL, sum, NULL, 10);
		g_autofree char *answer = NULL;
		g_autofree char *conv = convert(trimmed, &answer);
		if (conv)
			sr_add(groups[R_CONVERT], R_CONVERT, conv, NULL, answer, NULL, 10);
		sr_load_programs();
		for (guint i = 0; i < sr_programs->len; i++) {
			Hit *p = sr_programs->pdata[i];
			int s = name_score(p->name, low) * 2;
			const char *also = p->detail ? strchr(p->detail, '\x1f') : NULL;
			if (!s && also && name_score(also + 1, low))
				s = 1;
			if (!s)
				continue;
			Hit *h = hit_copy(p);
			h->score = s;
			g_ptr_array_add(groups[R_PROGRAM], h);
		}
		for (guint i = 0; i < G_N_ELEMENTS(sr_panes); i++) {
			int s = name_score(sr_panes[i].name, low) * 2;
			if (!s && strlen(low) >= 3 && name_score(sr_panes[i].words, low))
				s = 1;
			if (!s)
				continue;
			Hit *h = g_new0(Hit, 1);
			h->kind = R_PANE;
			h->name = g_strdup(sr_panes[i].name);
			h->cmd = g_strdup(sr_panes[i].id);
			h->icon = g_strdup(sr_panes[i].icon);
			h->detail = g_strdup(sr_panes[i].words);
			h->r = sr_panes[i].r; h->g = sr_panes[i].g; h->b = sr_panes[i].b;
			h->score = s;
			g_ptr_array_add(groups[R_PANE], h);
		}
		g_ptr_array_sort(groups[R_PROGRAM], by_program);
		g_ptr_array_sort(groups[R_PANE], by_score);
		if (sr.files && !strcmp(sr.files->q, trimmed)) {
			for (guint i = 0; i < sr.files->folders->len; i++)
				g_ptr_array_add(groups[R_FOLDER], hit_copy(sr.files->folders->pdata[i]));
			for (guint i = 0; i < sr.files->files->len; i++)
				g_ptr_array_add(groups[R_FILE], hit_copy(sr.files->files->pdata[i]));
		}
		sr_add(groups[R_WEB], R_WEB, trimmed, NULL, trimmed, NULL, 0);
		/* The meaning, if it has come for this text: the first in the list, all in the preview. */
		if (def.word && def.meanings && def.meanings[0] && !g_strcmp0(def.q, trimmed)) {
			const char *first = strchr(def.meanings[0], '\t');
			Hit *h = g_new0(Hit, 1);
			h->kind = R_DEFINE;
			h->name = g_strdup_printf("%s — %s", def.word, first ? first + 1 : def.meanings[0]);
			h->cmd = g_strdup(def.word);
			h->icon = g_strdup("g4-dictionary");
			g_autofree char *all = g_strjoinv("\n", def.meanings);
			h->detail = g_strdup_printf("%s\n%s", def.ipa ? def.ipa : "", all);
			g_ptr_array_add(groups[R_DEFINE], h);
		}
		/* The top hit: a sum, else the best program or pane if it starts with the text. */
		Hit *top = NULL;
		int from = -1;
		int order[] = {R_CALC, R_CONVERT, R_PROGRAM, R_PANE};
		for (guint i = 0; i < G_N_ELEMENTS(order) && !top; i++) {
			GPtrArray *g = groups[order[i]];
			if (g->len && (order[i] <= R_CONVERT || ((Hit *)g->pdata[0])->score >= 4)) {
				top = g->pdata[0];
				from = order[i];
			}
		}
		if (top) {
			g_ptr_array_add(groups[R_TOP], hit_copy(top));
			g_ptr_array_remove_index(groups[from], 0);
		}
	}
	/* Flatten: a heading, then up to its most of each group. */
	if (sr.hits)
		g_ptr_array_unref(sr.hits);
	if (sr.rows)
		g_array_unref(sr.rows);
	sr.hits = g_ptr_array_new_with_free_func(hit_free);
	sr.rows = g_array_new(FALSE, FALSE, sizeof(int));
	int order[] = {R_TOP, R_CALC, R_CONVERT, R_PROGRAM, R_PANE, R_DEFINE, R_FOLDER, R_FILE, R_WEB};
	for (guint g = 0; g < G_N_ELEMENTS(order); g++) {
		GPtrArray *a = groups[order[g]];
		if (!a->len)
			continue;
		int head = -1 - order[g];
		g_array_append_val(sr.rows, head);
		for (guint i = 0; i < a->len && (int)i < sr_most[order[g]]; i++) {
			int at = sr.hits->len;
			g_ptr_array_add(sr.hits, g_steal_pointer(&a->pdata[i]));
			g_array_append_val(sr.rows, at);
		}
	}
	for (int i = 0; i < R_KINDS; i++) {
		/* (The ones taken are NULL now: the free function is skipped for them.) */
		g_ptr_array_set_free_func(groups[i], NULL);
		for (guint j = 0; j < groups[i]->len; j++)
			if (groups[i]->pdata[j])
				hit_free(groups[i]->pdata[j]);
		g_ptr_array_unref(groups[i]);
	}
	sr.sel = sr.rows->len > 1 ? 1 : -1;
	sr.top = 0;
}

static void sr_resize(void)
{
	gboolean any = *gtk_entry_get_text(GTK_ENTRY(sr.entry)) != 0;
	gtk_widget_set_visible(sr.list, any);
	int h = SR_FIELD + (any ? SR_LIST_H : 0);
	gtk_widget_set_size_request(sr.win, sr.w, h);
	gtk_window_resize(GTK_WINDOW(sr.win), sr.w, h);
	if (gtk_widget_get_realized(sr.win) && !gdk_screen_is_composited(gtk_widget_get_screen(sr.win)))
		cut(gtk_widget_get_window(sr.win), sr.w, h, 12);
	gtk_widget_queue_draw(sr.win);
}

static void sr_rebuild(void);

static void fq_done(GObject *s, GAsyncResult *r, gpointer u)
{
	(void)s; (void)u;
	FileQuery *f = g_task_get_task_data(G_TASK(r));
	if (!sr.win || f->seq != sr.seq)
		return;
	if (sr.files)
		fq_free(sr.files);
	sr.files = f;
	sr_rebuild();
}

/* More has come for the same text (files, a meaning): the list again, the chosen row on
 * the same thing if it's still there (only if it was chosen: otherwise the first, as it
 * is for new text). */
static void sr_rebuild(void)
{
	Hit *was = sr.sel >= 0 && sr.sel < (int)sr.rows->len && g_array_index(sr.rows, int, sr.sel) >= 0
		? sr.hits->pdata[g_array_index(sr.rows, int, sr.sel)] : NULL;
	g_autofree char *was_name = was && sr.moved ? g_strdup(was->name) : NULL;
	int was_kind = was ? was->kind : -1;
	sr_build();
	for (guint i = 0; was_name && i < sr.rows->len; i++) {
		int at = g_array_index(sr.rows, int, i);
		Hit *h = at >= 0 ? sr.hits->pdata[at] : NULL;
		if (h && h->kind == was_kind && !strcmp(h->name, was_name)) {
			sr.sel = i;
			break;
		}
	}
	sr_resize();
	sr_keep_in_view();
	gtk_widget_queue_draw(sr.list);
}

/* ---- A word's meaning (g4-define, the Dictionary's: run in the background) ----
 *
 * Asked for a moment after the typing stops, only for one to three words of letters,
 * hyphens and apostrophes (two letters or more), and only where the Dictionary is: its
 * answer is "HEADWORD<tab>IPA" then "PART<tab>DEFINITION" lines. Kept with the text it
 * was for; the list shows the first meaning, the preview them all. */


static gboolean def_wanted(const char *q)
{
	int words = 0, letters = 0;
	gboolean in_word = FALSE;
	for (const char *p = q; *p; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);
		if (c == ' ') {
			in_word = FALSE;
			continue;
		}
		if (!g_unichar_isalpha(c) && c != '-' && c != '\'' && c != 0x2019)
			return FALSE;
		letters++;
		if (!in_word)
			words++;
		in_word = TRUE;
	}
	return words >= 1 && words <= 3 && letters >= 2;
}

static void def_done(GObject *o, GAsyncResult *r, gpointer u)
{
	g_autofree char *q = u, *out = NULL;
	GSubprocess *p = G_SUBPROCESS(o);
	gboolean ok = g_subprocess_communicate_utf8_finish(p, r, &out, NULL, NULL);
	int status = ok && g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : -1;
	g_object_unref(p);
	if (status == 3)
		def.none = TRUE;             /* (no dictionary installed: not asked again) */
	if (g_strcmp0(def.asking, q))
		return;                      /* (something newer is being asked) */
	g_clear_pointer(&def.asking, g_free);
	g_free(def.q);
	g_clear_pointer(&def.word, g_free);
	g_clear_pointer(&def.ipa, g_free);
	g_clear_pointer(&def.meanings, g_strfreev);
	def.q = g_strdup(q);
	if (status == 0 && out) {
		g_auto(GStrv) lines = g_strsplit(g_strchomp(out), "\n", -1);
		g_auto(GStrv) head = lines[0] ? g_strsplit(lines[0], "\t", 2) : NULL;
		if (head && head[0] && *head[0] && lines[1]) {
			def.word = g_strdup(head[0]);
			def.ipa = g_strdup(head[1] ? head[1] : "");
			def.meanings = g_strdupv(lines + 1);
		}
	}
	g_autofree char *now = sr.win ? g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(sr.entry)))) : NULL;
	if (def.word && now && !strcmp(now, q))
		sr_rebuild();
}

static gboolean def_ask(gpointer u)
{
	(void)u;
	def.timer = 0;
	if (!sr.win)
		return G_SOURCE_REMOVE;
	g_autofree char *q = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(sr.entry))));
	if (!g_strcmp0(q, def.q) || !g_strcmp0(q, def.asking))
		return G_SOURCE_REMOVE;
	g_auto(GStrv) words = g_strsplit(q, " ", -1);
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	g_ptr_array_add(argv, "g4-define");
	g_ptr_array_add(argv, "--max");
	g_ptr_array_add(argv, "6");
	for (char **w = words; *w; w++)
		if (**w)
			g_ptr_array_add(argv, *w);
	g_ptr_array_add(argv, NULL);
	GSubprocess *p = g_subprocess_newv((const char *const *)argv->pdata, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	if (!p) {
		def.none = TRUE;
		return G_SOURCE_REMOVE;
	}
	g_free(def.asking);
	def.asking = g_strdup(q);
	g_subprocess_communicate_utf8_async(p, NULL, NULL, def_done, g_strdup(q));
	return G_SOURCE_REMOVE;
}

/* The text changed: a meaning asked for a moment after the typing stops, if it's a word. */
static void def_changed(const char *q)
{
	if (def.timer)
		g_source_remove(def.timer);
	def.timer = 0;
	if (def.none || !def_wanted(q))
		return;
	if (def.have < 0) {
		g_autofree char *path = g_find_program_in_path("g4-define");
		def.have = path != NULL;
	}
	if (def.have)
		def.timer = g_timeout_add(150, def_ask, NULL);
	else
		def.none = TRUE;
}

/* Search opening: if there were no words to look in, are there now? (The Dictionary's
 * words are an App Store add-on: installed, they're used from the next opening on.) */
static void def_recheck(void)
{
	GStatBuf st;
	if (def.none && g_stat("/usr/share/g4linux/dictionary/index.noun", &st) == 0) {
		def.none = FALSE;
		def.have = -1;
	}
}

static void fq_task_data_free(gpointer p)
{
	FileQuery *f = p;
	/* Taken by the window (fq_done) unless it was out of date. */
	if (f != sr.files)
		fq_free(f);
}

static gboolean sr_find_files(gpointer u)
{
	(void)u;
	sr.files_timer = 0;
	if (!sr.win)
		return G_SOURCE_REMOVE;
	g_autofree char *q = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(sr.entry))));
	if (!*q)
		return G_SOURCE_REMOVE;
	FileQuery *f = g_new0(FileQuery, 1);
	f->q = g_steal_pointer(&q);
	f->seq = sr.seq;
	sr.gen_seen = idx.generation;
	GTask *t = g_task_new(NULL, NULL, fq_done, NULL);
	g_task_set_task_data(t, f, fq_task_data_free);
	g_task_run_in_thread(t, fq_thread);
	g_object_unref(t);
	return G_SOURCE_REMOVE;
}

/* The walk found more: look again, if the window's open. */
static gboolean idx_progress(gpointer u)
{
	(void)u;
	if (sr.win && idx.generation != sr.gen_seen && !sr.files_timer)
		sr.files_timer = g_timeout_add(100, sr_find_files, NULL);
	return G_SOURCE_REMOVE;
}

static void sr_changed(GtkEditable *e, gpointer u)
{
	(void)e; (void)u;
	sr.seq++;
	sr.moved = FALSE;
	sr_build();
	sr_resize();
	gtk_widget_queue_draw(sr.list);
	if (sr.files_timer)
		g_source_remove(sr.files_timer);
	/* Files a moment after the typing stops (a G4 has better things to do between keys). */
	sr.files_timer = g_timeout_add(110, sr_find_files, NULL);
	g_autofree char *q = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(sr.entry))));
	def_changed(q);
}

/* ---- Opening ---- */

static void sr_open(Hit *h, gboolean reveal)
{
	if (!h)
		return;
	if (reveal) {
		const char *path = h->path;
		if (path) {
			g_autofree char *q = g_shell_quote(path);
			g_autofree char *cmd = g_strdup_printf("exec g4-files %s", q);
			run(cmd);
			sr_close();
		}
		return;
	}
	switch (h->kind) {
	case R_PROGRAM:
		run(h->cmd);
		break;
	case R_PANE: {
		g_autofree char *cmd = g_strdup_printf("exec g4-settings %s", h->cmd);
		run(cmd);
		break;
	}
	case R_CALC:
	case R_CONVERT:
		gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), h->cmd, -1);
		break;
	case R_FOLDER: {
		g_autofree char *q = g_shell_quote(h->path);
		g_autofree char *cmd = g_strdup_printf("exec g4-files %s", q);
		run(cmd);
		break;
	}
	case R_FILE: {
		g_autofree char *uri = g_filename_to_uri(h->path, NULL, NULL);
		if (!g_app_info_launch_default_for_uri(uri, NULL, NULL)) {
			g_autofree char *q = g_shell_quote(h->path);
			g_autofree char *cmd = g_strdup_printf("exec g4-files %s", q);
			run(cmd);
		}
		break;
	}
	case R_DEFINE: {
		g_autofree char *q = g_shell_quote(h->cmd);
		g_autofree char *cmd = g_strdup_printf("exec g4-dictionary %s", q);
		run(cmd);
		break;
	}
	case R_WEB: {
		g_autofree char *esc = g_uri_escape_string(h->cmd, NULL, FALSE);
		g_autofree char *url = g_strdup_printf("https://duckduckgo.com/?q=%s", esc);
		g_autofree char *q = g_shell_quote(url);
		g_autofree char *cmd = g_strdup_printf("exec g4-run web g4-browser %s", q);
		run(cmd);
		break;
	}
	}
	sr_close();
}

static Hit *sr_chosen(void)
{
	if (!sr.rows || sr.sel < 0 || sr.sel >= (int)sr.rows->len)
		return NULL;
	int at = g_array_index(sr.rows, int, sr.sel);
	return at >= 0 ? sr.hits->pdata[at] : NULL;
}

static void sr_move(int by)
{
	if (!sr.rows || !sr.rows->len)
		return;
	/* A row at a time (over the headings), as far as it can go. */
	int step = by > 0 ? 1 : -1;
	for (int k = 0; k < abs(by); k++) {
		int i = sr.sel;
		do {
			i += step;
		} while (i >= 0 && i < (int)sr.rows->len && g_array_index(sr.rows, int, i) < 0);
		if (i < 0 || i >= (int)sr.rows->len)
			break;
		sr.sel = i;
	}
	sr.moved = TRUE;
	sr_keep_in_view();
	gtk_widget_queue_draw(sr.list);
}

static gboolean sr_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	gboolean cmd = (e->state & (GDK_SUPER_MASK | GDK_MOD4_MASK)) != 0;
	switch (e->keyval) {
	case GDK_KEY_Escape:
		sr_close();
		return TRUE;
	case GDK_KEY_space:
		if (cmd) {
			sr_close();
			return TRUE;
		}
		return FALSE;
	case GDK_KEY_Down:
		sr_move(1);
		return TRUE;
	case GDK_KEY_Up:
		sr_move(-1);
		return TRUE;
	case GDK_KEY_Page_Down:
		sr_move(8);
		return TRUE;
	case GDK_KEY_Page_Up:
		sr_move(-8);
		return TRUE;
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter:
		sr_open(sr_chosen(), cmd);
		return TRUE;
	}
	return FALSE;
}

static int sr_row_at(double y)
{
	double at = 6;
	for (int i = sr.top; i < (int)sr.rows->len; i++) {
		double h = g_array_index(sr.rows, int, i) < 0 ? SR_HEAD : SR_ROW;
		if (y >= at && y < at + h)
			return g_array_index(sr.rows, int, i) < 0 ? -1 : i;
		at += h;
	}
	return -1;
}

static gboolean sr_click(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	/* Outside the window (the grab sends those here too): close. */
	GtkAllocation a;
	gtk_widget_get_allocation(sr.win, &a);
	int ox, oy;
	gdk_window_get_origin(gtk_widget_get_window(sr.win), &ox, &oy);
	if (e->x_root < ox || e->y_root < oy || e->x_root >= ox + a.width || e->y_root >= oy + a.height) {
		sr_close();
		return TRUE;
	}
	if (w != sr.list || e->x >= SR_LIST_W)
		return FALSE;
	int row = sr_row_at(e->y);
	if (row < 0)
		return TRUE;
	if (e->type == GDK_2BUTTON_PRESS) {
		sr_open(sr_chosen(), (e->state & (GDK_SUPER_MASK | GDK_MOD4_MASK)) != 0);
		return TRUE;
	}
	sr.sel = row;
	sr.moved = TRUE;
	gtk_widget_queue_draw(sr.list);
	return TRUE;
}

static gboolean sr_scroll(GtkWidget *w, GdkEventScroll *e, gpointer u)
{
	(void)w; (void)u;
	int last = (int)sr.rows->len - sr_rows_shown();
	if (e->direction == GDK_SCROLL_DOWN && sr.top < last)
		sr.top++;
	else if (e->direction == GDK_SCROLL_UP && sr.top > 0)
		sr.top--;
	gtk_widget_queue_draw(sr.list);
	return TRUE;
}

/* The magnifying glass, in the field and in the menu bar. */
static void magnifier(cairo_t *cr, double cx, double cy, double r, double width)
{
	cairo_new_path(cr);              /* (not joined to whatever was drawn before it) */
	cairo_set_line_width(cr, width);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_arc(cr, cx - r * .25, cy - r * .25, r, 0, 2 * G_PI);
	cairo_stroke(cr);
	cairo_move_to(cr, cx - r * .25 + r * .72, cy - r * .25 + r * .72);
	cairo_line_to(cr, cx + r * 1.25, cy + r * 1.25);
	cairo_set_line_width(cr, width * 1.35);
	cairo_stroke(cr);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
}

static gboolean sr_glass_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	cairo_set_source_rgba(cr, 0, 0, 0, .5);
	magnifier(cr, gtk_widget_get_allocated_width(w) / 2.0 + 2, SR_FIELD / 2.0 - 1, 8, 2);
	return FALSE;
}

/* The window's ground: the wallpaper behind it, frosted, lightened as Catalina's. */
static gboolean sr_win_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	gboolean see = gdk_screen_is_composited(gtk_widget_get_screen(w));
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	rounded(cr, 0, 0, W, H, 12);
	cairo_save(cr);
	cairo_clip_preserve(cr);
	if (sr.glass) {
		cairo_set_source_surface(cr, sr.glass, 0, 0);
		cairo_paint_with_alpha(cr, see ? .9 : 1);
	}
	set_look(cr, 0xf6f6f7, 0x282829, see ? .74 : .80);
	cairo_paint(cr);
	cairo_restore(cr);
	cairo_new_path(cr);
	rounded(cr, .5, .5, W - 1, H - 1, 11.5);
	cairo_set_source_rgba(cr, 0, 0, 0, .22);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	return FALSE;
}

static void sr_close(void)
{
	if (!sr.win)
		return;
	if (sr.files_timer)
		g_source_remove(sr.files_timer);
	sr.files_timer = 0;
	grab_release();
	gtk_widget_destroy(sr.win);
	sr.win = NULL;
	g_clear_pointer(&sr.glass, cairo_surface_destroy);
	g_clear_pointer(&sr.preview, cairo_surface_destroy);
	g_clear_pointer(&sr.preview_for, g_free);
	if (sr.files)
		fq_free(sr.files);
	sr.files = NULL;
	if (sr.hits)
		g_ptr_array_unref(sr.hits);
	if (sr.rows)
		g_array_unref(sr.rows);
	sr.hits = NULL;
	sr.rows = NULL;
	sr.seq++;
}

static void search_toggle(void)
{
	if (sr.win) {
		sr_close();
		return;
	}
	idx_start();
	def_recheck();
	if (!sr.icons)
		sr.icons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)cairo_surface_destroy);
	sr.w = MIN(SR_W, SW - 80);
	sr.x = (SW - sr.w) / 2;
	sr.y = MAX(BAR + 40, SH * 18 / 100);
	double light;
	sr.glass = frost(sr.x, sr.y, sr.w, SR_FIELD + SR_LIST_H, 14, &light);

	sr.win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_style_context_add_class(gtk_widget_get_style_context(sr.win), "g4-search");
	gtk_widget_set_app_paintable(sr.win, TRUE);
	GdkScreen *s = gtk_widget_get_screen(sr.win);
	if (gdk_screen_is_composited(s) && gdk_screen_get_rgba_visual(s))
		gtk_widget_set_visual(sr.win, gdk_screen_get_rgba_visual(s));
	gtk_window_move(GTK_WINDOW(sr.win), MX + sr.x, MY + sr.y);   /* (the main display) */
	g_signal_connect(sr.win, "draw", G_CALLBACK(sr_win_draw), NULL);
	g_signal_connect(sr.win, "key-press-event", G_CALLBACK(sr_key), NULL);
	gtk_widget_add_events(sr.win, GDK_BUTTON_PRESS_MASK);
	g_signal_connect(sr.win, "button-press-event", G_CALLBACK(sr_click), NULL);

	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_container_add(GTK_CONTAINER(sr.win), col);
	sr.glass_area = gtk_drawing_area_new();
	gtk_widget_set_size_request(sr.glass_area, 44, SR_FIELD);
	g_signal_connect(sr.glass_area, "draw", G_CALLBACK(sr_glass_draw), NULL);
	gtk_box_pack_start(GTK_BOX(row), sr.glass_area, FALSE, FALSE, 0);
	sr.entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(sr.entry), "Search");
	gtk_entry_set_has_frame(GTK_ENTRY(sr.entry), FALSE);
	gtk_widget_set_valign(sr.entry, GTK_ALIGN_CENTER);
	g_signal_connect(sr.entry, "changed", G_CALLBACK(sr_changed), NULL);
	gtk_box_pack_start(GTK_BOX(row), sr.entry, TRUE, TRUE, 0);
	gtk_widget_set_margin_end(sr.entry, 14);
	gtk_widget_set_size_request(row, -1, SR_FIELD);
	gtk_box_pack_start(GTK_BOX(col), row, FALSE, FALSE, 0);
	sr.list = gtk_drawing_area_new();
	gtk_widget_set_size_request(sr.list, sr.w, SR_LIST_H);
	gtk_widget_add_events(sr.list, GDK_BUTTON_PRESS_MASK | GDK_SCROLL_MASK);
	g_signal_connect(sr.list, "draw", G_CALLBACK(sr_list_draw), NULL);
	g_signal_connect(sr.list, "button-press-event", G_CALLBACK(sr_click), NULL);
	g_signal_connect(sr.list, "scroll-event", G_CALLBACK(sr_scroll), NULL);
	gtk_box_pack_start(GTK_BOX(col), sr.list, FALSE, FALSE, 0);
	gtk_widget_show_all(col);
	gtk_widget_set_no_show_all(sr.list, TRUE);
	gtk_widget_hide(sr.list);
	sr.hits = g_ptr_array_new_with_free_func(hit_free);
	sr.rows = g_array_new(FALSE, FALSE, sizeof(int));
	sr.sel = -1;
	gtk_widget_realize(sr.win);
	sr_resize();
	gtk_widget_show(sr.win);
	gtk_widget_grab_focus(sr.entry);
	grab_hold(sr.win, NULL, TRUE);
	sr_load_programs();
}

/* ---- The magnifying glass at the menu bar's right ---- */

static gboolean draw_search_item(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	ink(w, cr, 1);
	magnifier(cr, gtk_widget_get_allocated_width(w) / 2.0, BAR / 2.0, 4.6, 1.6);
	return TRUE;
}

static gboolean on_search_item(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	search_toggle();
	return TRUE;
}

static void search_bar_item(GtkWidget *menubar)
{
	GtkWidget *item = bar_item(menubar, drawing(14, G_CALLBACK(draw_search_item)), NULL);   /* (as wide as the glass) */
	gtk_widget_set_tooltip_text(item, "Search (Command-Space)");
	g_signal_connect(item, "button-press-event", G_CALLBACK(on_search_item), NULL);
}
