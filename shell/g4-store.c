/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-store: the App Store, as the Mac's. Finds, installs and removes software from G4
 * Linux's repository, with the `g4` command underneath (as root through pkexec, which
 * asks for the owner's password): nothing here installs anything itself.
 *
 *   Search, Discover (a featured app's big card, two more beside each other, then rows of
 *   apps), Create, Work, Play, Develop, Categories, Updates: down the side, as on the Mac.
 *   Each app: its icon, name and one line, and GET, OPEN or UPDATE; while it installs,
 *   a ring that fills. A click on an app: its page, with its screenshots, size,
 *   version, who built it and its licence.
 *
 * Its shelves come from store.conf: G4 Linux's website serves the latest, kept in
 * ~/.cache/g4linux; a copy comes with the system for when the Mac is offline. Each app's
 * group (Create, Work, Play, Develop) is its store.conf "group=", else follows from its
 * package (games and players: Play; pictures and recordings: Create; programming:
 * Develop; the rest: Work); its screenshots are "screenshots=" (names in
 * /usr/share/g4linux/store/screens, or https addresses, fetched once), else
 * NAME-1.jpg, NAME-2.jpg... there (NAME: its package's). Sizes, versions and licences
 * come from the repository's own list of packages, which `g4` keeps (read in the
 * background: the window shows first). Updates arrive with Software Update, all at once:
 * UPDATE opens it (System Settings › Software Update).
 *
 *   g4-store [--search WORDS] [--page PAGE]
 *
 * (For tests: G4_STORE_DATA instead of /usr/share/g4linux, G4_STORE_PKGDB instead of
 * /var/db/pkg, G4_STORE_INDEX for the package list, G4_STORE_REPOS instead of
 * /var/db/repos, G4_STORE_OFFLINE: the website not asked.)
 */
#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <glob.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "g4menu.h"

#define DATA "/usr/share/g4linux"
#define STORE_URL "https://g4linux.com/store.conf"

typedef struct {
	char *name, *package, *blurb, *icon, *open, *category, *banner, *group;
	char **screens;
	gboolean featured, curated;
} App;

/* What the repository's list says of a package. */
typedef struct {
	char *version, *license;
	gint64 size;
} Info;

static GtkWidget *win, *sidebar, *content, *search, *scroller;
static GtkWidget *updates_badge;
static GPtrArray *apps;          /* the shelves (store.conf) */
static GPtrArray *apps_shown;    /* the shelves the page was made from, if they've been replaced since */
static GPtrArray *everything;    /* the whole repository (g4 catalogue), for searching */
static gboolean everything_asked;
static char **categories;
static char *page;               /* discover, create, work, play, develop, own, categories, updates,
				  * search, cat:NAME, app:PACKAGE */
static char *before_app;         /* the page an app's page goes back to */
static GHashTable *index_info;   /* category/name -> Info, once read */
static GPtrArray *rings;         /* the progress rings showing (weak: gone with their pages) */
static guint ring_tick;
static double ring_spin;
static gint64 started;           /* (when it started: G4_STORE_TIMING says how soon it showed) */
static guint page_gen;           /* counts the pages shown: a page's late work checks it's still up */
static gulong rest_hook;         /* Discover's rows, waiting for the cards to be drawn */

/* The one install or removal at a time. The job and the queue keep their own copies
 * of the apps: the shelves are reloaded when the website's arrive. */
static struct {
	App *app;
	gboolean removing;
	GSubprocess *proc;
	GDataInputStream *out;
	char *line;
	double fraction;         /* how far, 0 to 1; below 0 while not yet known */
} job;
static GQueue waiting = G_QUEUE_INIT;

/* What is installing, along the bottom of the window, whichever page shows. */
static struct {
	GtkWidget *revealer, *icon_box, *name, *status, *bar, *next;
	guint pulse;
} act;

static void show_page(void);
static void refresh_actions(GtkWidget *w, gpointer u);
static void show_activity(void);
static void go(const char *where);

/* ---- Where things are ---- */

static const char *data_dir(void)
{
	const char *d = g_getenv("G4_STORE_DATA");
	return d && *d ? d : DATA;
}

static const char *pkgdb(void)
{
	const char *d = g_getenv("G4_STORE_PKGDB");
	return d && *d ? d : "/var/db/pkg";
}

/* This system's release, as os-release's VERSION_ID gives it: 2026 for 2026.12.x, 2027 for
 * G4 Linux 27 (0 if unknown). An app with before=N shows only where this is below N. */
static int release_year(void)
{
	static int year = -1;
	if (year < 0) {
		g_autofree char *text = NULL;
		year = 0;
		if (g_file_get_contents("/etc/os-release", &text, NULL, NULL)) {
			const char *v = strstr(text, "\nVERSION_ID=");
			if (v) {
				v += strlen("\nVERSION_ID=");
				if (*v == '"')
					v++;
				year = atoi(v);
			}
		}
	}
	return year;
}

static char *cache_path(const char *name)
{
	return g_build_filename(g_get_user_cache_dir(), "g4linux", name, NULL);
}

/* ---- The shelves ---- */

static void app_free(App *a)
{
	g_free(a->name); g_free(a->package); g_free(a->blurb); g_free(a->icon);
	g_free(a->open); g_free(a->category); g_free(a->banner); g_free(a->group);
	g_strfreev(a->screens);
	g_free(a);
}

static App *app_dup(const App *a)
{
	App *c = g_new0(App, 1);
	c->name = g_strdup(a->name); c->package = g_strdup(a->package); c->blurb = g_strdup(a->blurb);
	c->icon = g_strdup(a->icon); c->open = g_strdup(a->open); c->category = g_strdup(a->category);
	c->banner = g_strdup(a->banner); c->group = g_strdup(a->group);
	c->screens = g_strdupv(a->screens);
	c->featured = a->featured; c->curated = a->curated;
	return c;
}

/* An app's group, as the Mac's sidebar has them: store.conf's group=, else from its package. */
static const char *group_of(App *a)
{
	if (a->group && *a->group)
		return a->group;
	const char *p = a->package ? a->package : "";
	static const struct { const char *prefix, *group; } rules[] = {
		{"games-", "play"}, {"media-video/", "play"}, {"media-sound/", "play"}, {"g4linux/music", "play"},
		{"g4linux/radio", "play"}, {"net-misc/yt-dlp", "play"},
		{"media-gfx/", "create"}, {"g4linux/pictures", "create"}, {"g4linux/voicememos", "create"},
		{"g4linux/text", "create"},
		{"dev-", "develop"}, {"g4linux/terminal", "develop"}, {"g4linux/claude", "develop"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(rules); i++)
		if (g_str_has_prefix(p, rules[i].prefix))
			return rules[i].group;
	return "work";
}

static void load_store(void)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *cached = cache_path("store.conf");
	g_autofree char *shipped = g_build_filename(data_dir(), "shell", "store.conf", NULL);
	if ((g_getenv("G4_STORE_OFFLINE") || !g_key_file_load_from_file(k, cached, G_KEY_FILE_NONE, NULL)) &&
	    !g_key_file_load_from_file(k, shipped, G_KEY_FILE_NONE, NULL))
		g_warning("no store.conf");
	/* The page's buttons and tiles point at the apps it was made from: those are kept
	 * until it goes (the website's store.conf can come while an app's page is up). */
	if (apps && !apps_shown)
		apps_shown = apps;
	else if (apps)
		g_ptr_array_unref(apps);
	apps = g_ptr_array_new_with_free_func((GDestroyNotify)app_free);
	g_strfreev(categories);
	categories = g_key_file_get_string_list(k, "Store", "categories", NULL, NULL);
	g_auto(GStrv) groups = g_key_file_get_groups(k, NULL);
	for (char **g = groups; g && *g; g++) {
		if (!strcmp(*g, "Store"))
			continue;
		App *a = g_new0(App, 1);
		a->name = g_strdup(*g);
		a->package = g_key_file_get_string(k, *g, "package", NULL);
		a->blurb = g_key_file_get_string(k, *g, "blurb", NULL);
		a->icon = g_key_file_get_string(k, *g, "icon", NULL);
		a->open = g_key_file_get_string(k, *g, "open", NULL);
		a->category = g_key_file_get_string(k, *g, "category", NULL);
		a->banner = g_key_file_get_string(k, *g, "banner", NULL);
		a->group = g_key_file_get_string(k, *g, "group", NULL);
		a->screens = g_key_file_get_string_list(k, *g, "screenshots", NULL, NULL);
		a->featured = g_key_file_get_boolean(k, *g, "featured", NULL);
		a->curated = TRUE;
		int before = g_key_file_get_integer(k, *g, "before", NULL);
		if (before > 0 && release_year() >= before) {   /* for earlier releases only */
			app_free(a);
			continue;
		}
		/* Not yet tried on a real G4 (and perhaps not built yet): the website's copy leaves
		 * these out, and so does the copy that comes with the system. G4_STORE_UNTESTED=1
		 * shows them, for testing. */
		if (g_key_file_get_boolean(k, *g, "untested", NULL) && !g_getenv("G4_STORE_UNTESTED")) {
			app_free(a);
			continue;
		}
		if (a->package)
			g_ptr_array_add(apps, a);
		else
			app_free(a);
	}
}

/* The newest shelves from the website, for next time and now. */
static void on_store_fetched(GObject *o, GAsyncResult *r, gpointer file)
{
	g_autofree char *part = file;
	if (g_subprocess_wait_check_finish(G_SUBPROCESS(o), r, NULL)) {
		g_autoptr(GKeyFile) k = g_key_file_new();
		g_autofree char *dest = cache_path("store.conf");
		if (g_key_file_load_from_file(k, part, G_KEY_FILE_NONE, NULL) && g_rename(part, dest) == 0) {
			load_store();
			if (strcmp(page, "search") && !g_str_has_prefix(page, "app:"))
				show_page();
			return;
		}
	}
	g_unlink(part);
}

static void fetch_store(void)
{
	g_autofree char *dest = cache_path("store.conf"), *dir = g_path_get_dirname(dest);
	g_mkdir_with_parents(dir, 0755);
	char *part = g_strconcat(dest, ".part", NULL);
	const char *argv[] = {"curl", "-fsSL", "--max-time", "20", "-o", part, STORE_URL, NULL};
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	if (p)
		g_subprocess_wait_check_async(p, NULL, on_store_fetched, part);
	else
		g_free(part);
}

/* ---- The repository's own list (sizes, versions, licences) ---- */

static void info_free(Info *i)
{
	g_free(i->version);
	g_free(i->license);
	g_free(i);
}

/* The list `g4` keeps: Portage's Packages index of G4 Linux's packages. */
static char *index_path(void)
{
	const char *t = g_getenv("G4_STORE_INDEX");
	if (t && *t)
		return g_strdup(t);
	g_autofree char *mine = cache_path("Packages");
	const char *where[] = {"/var/cache/g4linux/Packages", mine};
	for (guint i = 0; i < G_N_ELEMENTS(where); i++)
		if (g_file_test(where[i], G_FILE_TEST_IS_REGULAR))
			return g_strdup(where[i]);
	return NULL;
}

/* Versions, newest last: dotted numbers as numbers, then the revision. */
static int vercmp(const char *a, const char *b)
{
	g_autofree char *ka = g_utf8_collate_key_for_filename(a, -1), *kb = g_utf8_collate_key_for_filename(b, -1);
	return strcmp(ka, kb);
}

static void read_index(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src; (void)data; (void)c;
	GHashTable *h = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)info_free);
	g_autofree char *path = index_path(), *raw = NULL;
	if (path && g_file_get_contents(path, &raw, NULL, NULL)) {
		g_autofree char *text = g_strconcat(raw, "\n\n", NULL);    /* (the last block ends too) */
		char *cpv = NULL, *license = NULL;
		gint64 size = -1;
		for (char *line = text, *next; line; line = next) {
			next = strchr(line, '\n');
			if (next)
				*next++ = 0;
			if (!*line) {
				/* A package's block ends: kept if it's the newest of its name. */
				if (cpv) {
					GMatchInfo *m = NULL;
					static GRegex *re;
					if (!re)
						re = g_regex_new("^(.+?)-(\\d[^-]*(?:-r\\d+)?)$", 0, 0, NULL);
					if (g_regex_match(re, cpv, 0, &m)) {
						char *cp = g_match_info_fetch(m, 1), *ver = g_match_info_fetch(m, 2);
						Info *had = g_hash_table_lookup(h, cp);
						if (!had || vercmp(ver, had->version) > 0) {
							Info *i = g_new0(Info, 1);
							i->version = ver;
							i->license = license;
							i->size = size;
							license = NULL;
							g_hash_table_replace(h, cp, i);
						} else {
							g_free(cp);
							g_free(ver);
						}
					}
					g_match_info_free(m);
				}
				g_clear_pointer(&cpv, g_free);
				g_clear_pointer(&license, g_free);
				size = -1;
				continue;
			}
			if (g_str_has_prefix(line, "CPV: "))
				cpv = g_strdup(line + 5);
			else if (g_str_has_prefix(line, "LICENSE: "))
				license = g_strdup(line + 9);
			else if (g_str_has_prefix(line, "SIZE: "))
				size = g_ascii_strtoll(line + 6, NULL, 10);
		}
		g_free(cpv);
		g_free(license);
	}
	g_task_return_pointer(t, h, (GDestroyNotify)g_hash_table_unref);
}

static void on_index(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)o; (void)u;
	GHashTable *h = g_task_propagate_pointer(G_TASK(r), NULL);
	if (!h)
		return;
	if (index_info)
		g_hash_table_unref(index_info);
	index_info = h;
	/* Now it can say versions, sizes and UPDATE: an app's page and Updates are made again;
	 * elsewhere just the buttons (a G4 needn't make the whole page twice). */
	if (page && (g_str_has_prefix(page, "app:") || !strcmp(page, "updates")))
		show_page();
	else if (content)
		refresh_actions(content, NULL);
}

static gboolean start_index(gpointer u)
{
	(void)u;
	GTask *t = g_task_new(NULL, NULL, on_index, NULL);
	g_task_run_in_thread(t, read_index);
	g_object_unref(t);
	return G_SOURCE_REMOVE;
}

static Info *info_of(const char *package)
{
	return index_info ? g_hash_table_lookup(index_info, package) : NULL;
}

/* ---- What is installed ---- */

/* Its installed version (Portage keeps a folder for each installed package), or NULL. */
static char *installed_version(const char *package)
{
	g_autofree char *pattern = g_strdup_printf("%s/%s-[0-9]*", pkgdb(), package);
	glob_t g;
	char *v = NULL;
	if (glob(pattern, GLOB_NOSORT, NULL, &g) == 0 && g.gl_pathc > 0) {
		const char *slash = strrchr(package, '/');
		const char *name = slash ? slash + 1 : package;
		const char *base = strrchr(g.gl_pathv[0], '/');
		base = base ? base + 1 : g.gl_pathv[0];
		if (g_str_has_prefix(base, name) && base[strlen(name)] == '-')
			v = g_strdup(base + strlen(name) + 1);
	}
	globfree(&g);
	return v;
}

static gboolean installed(const char *package)
{
	g_autofree char *v = installed_version(package);
	return v != NULL;
}

/* A newer version than this Mac's in the repository: it comes with Software Update. */
static gboolean has_update(App *a)
{
	g_autofree char *have = installed_version(a->package);
	Info *i = info_of(a->package);
	return have && i && i->version && vercmp(i->version, have) > 0;
}

/* G4 Linux's own core: the store doesn't offer to remove it. */
static gboolean core(const char *package)
{
	static const char *keep[] = {"g4linux/system", "g4linux/desktop", "g4linux/apps", "g4linux/media", "g4linux/web",
				     "g4linux/branding", "g4linux/shell", "g4linux/installer", "g4linux/splash",
				     "g4linux/browser", "g4linux/wifi-firmware", "g4linux/personal"};
	for (guint i = 0; i < G_N_ELEMENTS(keep); i++)
		if (!strcmp(package, keep[i]))
			return TRUE;
	return FALSE;
}

/* Everything in the repository, for searching: g4 catalogue's lines, kept in
 * ~/.cache/g4linux/catalogue (the next search needn't wait for it). */
static void take_catalogue(const char *out)
{
	if (everything)
		g_ptr_array_unref(everything);
	everything = g_ptr_array_new_with_free_func((GDestroyNotify)app_free);
	g_auto(GStrv) lines = g_strsplit(out, "\n", -1);
	for (char **l = lines; *l; l++) {
		g_auto(GStrv) f = g_strsplit(*l, "\t", 4);
		if (g_strv_length(f) != 4)
			continue;
		App *a = g_new0(App, 1);
		const char *slash = strchr(f[0], '/');
		a->name = g_strdup(slash ? slash + 1 : f[0]);
		a->package = g_strdup(f[0]);
		a->blurb = g_strdup(f[3]);
		g_ptr_array_add(everything, a);
	}
}

static void on_catalogue(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)u;
	g_autofree char *out = NULL;
	if (!g_subprocess_communicate_utf8_finish(G_SUBPROCESS(o), r, &out, NULL, NULL) || !out || !*out)
		return;
	take_catalogue(out);
	g_autofree char *f = cache_path("catalogue");
	g_file_set_contents(f, out, -1, NULL);
	if (page && !strcmp(page, "search"))
		show_page();
}

static void fetch_everything(void)
{
	if (everything_asked)
		return;
	everything_asked = TRUE;
	g_autofree char *f = cache_path("catalogue"), *text = NULL;
	GStatBuf st;
	if (g_file_get_contents(f, &text, NULL, NULL) && !g_stat(f, &st)) {
		take_catalogue(text);
		if (time(NULL) - st.st_mtime < 6 * 3600)
			return;          /* (fresh enough) */
	}
	const char *argv[] = {"g4", "catalogue", NULL};
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	if (p)
		g_subprocess_communicate_utf8_async(p, NULL, NULL, on_catalogue, NULL);
}

/* ---- Installing and removing, one at a time ---- */

static void start_next(void);

/* emerge's lines, as a person would say them, and how far along each says it is
 * (*frac, when it says: each package is downloaded, unpacked, installed in turn). */
static char *plain(const char *line, double *frac)
{
	g_autofree char *l = g_strstrip(g_strdup(line));
	int n, of;
	char what[256];
	gboolean emerging = sscanf(l, ">>> Emerging binary (%d of %d) %255s", &n, &of, what) == 3;
	if (emerging || sscanf(l, ">>> Installing (%d of %d) %255s", &n, &of, what) == 3) {
		if (of > 0)
			*frac = (n - 1 + (emerging ? .3 : .6)) / of;
		char *colon = strstr(what, "::");
		if (colon)
			*colon = 0;
		char *name = strchr(what, '/') ? strchr(what, '/') + 1 : what;
		for (char *d = name; (d = strchr(d, '-')); d++)     /* without its version */
			if (g_ascii_isdigit(d[1])) {
				*d = 0;
				break;
			}
		return g_strdup_printf("Installing %d of %d: %s", n, of, name);
	}
	if (sscanf(l, ">>> Completed (%d of %d)", &n, &of) == 2) {
		if (of > 0)
			*frac = (double)n / of;
		return NULL;
	}
	if (sscanf(l, ">>> Fetching (%d of %d)", &n, &of) == 2) {
		if (of > 0)
			*frac = (n - 1) / (double)of;
		return g_strdup_printf("Downloading %d of %d…", n, of);
	}
	if (g_str_has_prefix(l, "Calculating dependencies"))
		return g_strdup("Working out what it needs…");
	if (g_str_has_prefix(l, "* ") && strlen(l) > 2)
		return g_strdup(l + 2);
	if (g_str_has_prefix(l, "Installing ") || g_str_has_prefix(l, "Removing ") || g_str_has_prefix(l, "Downloading "))
		return g_strdup(l);
	return NULL;
}

static void redraw_rings(void)
{
	for (guint i = 0; rings && i < rings->len; i++)
		gtk_widget_queue_draw(rings->pdata[i]);
}

static gboolean on_ring_tick(gpointer u)
{
	(void)u;
	if (!job.app || job.fraction >= 0) {
		ring_tick = 0;
		redraw_rings();
		return G_SOURCE_REMOVE;
	}
	ring_spin += .16;
	redraw_rings();
	return G_SOURCE_CONTINUE;
}

static void on_line(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)u;
	g_autofree char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(o), r, NULL, NULL);
	if (!line)
		return;
	double f = -1;
	char *said = plain(line, &f);
	if (f > job.fraction)
		job.fraction = f;
	if (said) {
		g_free(job.line);
		job.line = said;
	}
	if (said || f >= 0) {
		show_activity();
		redraw_rings();
	}
	g_data_input_stream_read_line_async(job.out, G_PRIORITY_DEFAULT, NULL, on_line, NULL);
}

static void on_job_done(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)u;
	GError *e = NULL;
	gboolean ok = g_subprocess_wait_check_finish(G_SUBPROCESS(o), r, &e);
	int code = g_subprocess_get_if_exited(G_SUBPROCESS(o)) ? g_subprocess_get_exit_status(G_SUBPROCESS(o)) : -1;
	App *a = job.app;
	gboolean removing = job.removing;
	g_clear_object(&job.out);
	g_clear_object(&job.proc);
	g_clear_pointer(&job.line, g_free);
	job.app = NULL;
	show_activity();
	/* pkexec: 126 when the password wasn't given, 127 when it was refused. */
	if (!ok && code != 126 && code != 127) {
		GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(win), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK,
						      removing ? "%s wasn't removed" : "%s didn't install", a->name);
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s",
			removing ? "Something else may still need it. A Terminal's `g4 remove` says what."
				 : "Is this Mac online? A Terminal's `g4 install` shows the whole story.");
		gtk_dialog_run(GTK_DIALOG(d));
		gtk_widget_destroy(d);
	}
	g_clear_error(&e);
	app_free(a);
	start_next();
	/* Closed while it worked: done now. */
	if (!job.app && !gtk_widget_get_visible(win)) {
		g_application_quit(g_application_get_default());
		return;
	}
	show_page();
}

static void start_next(void)
{
	if (job.app || g_queue_is_empty(&waiting))
		return;
	job.app = g_queue_pop_head(&waiting);
	job.removing = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(win), job.app->package)) == 2;
	g_object_set_data(G_OBJECT(win), job.app->package, NULL);
	const char *argv[] = {"pkexec", "/usr/bin/g4", job.removing ? "remove" : "install", job.app->package, NULL};
	g_autoptr(GError) e = NULL;
	job.proc = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, &e);
	if (!job.proc) {
		g_clear_pointer(&job.app, app_free);
		return;
	}
	job.line = g_strdup(job.removing ? "Removing…" : "Starting…");
	job.fraction = -1;
	job.out = g_data_input_stream_new(g_subprocess_get_stdout_pipe(job.proc));
	g_data_input_stream_read_line_async(job.out, G_PRIORITY_DEFAULT, NULL, on_line, NULL);
	g_subprocess_wait_check_async(job.proc, NULL, on_job_done, NULL);
	if (!ring_tick)
		ring_tick = g_timeout_add(40, on_ring_tick, NULL);
	show_activity();
}

static void queue(App *a, gboolean remove)
{
	g_object_set_data(G_OBJECT(win), a->package, GINT_TO_POINTER(remove ? 2 : 1));
	g_queue_push_tail(&waiting, app_dup(a));
	start_next();
	show_activity();
	show_page();
}

static void on_get(GtkButton *b, App *a)
{
	(void)b;
	queue(a, FALSE);
}

static void on_open(GtkButton *b, App *a)
{
	(void)b;
	g_autoptr(GError) e = NULL;
	if (!g_spawn_command_line_async(a->open, &e))
		g_warning("%s", e->message);
}

/* Updates come with Software Update, everything at once: System Settings' pane. */
static void open_software_update(void)
{
	g_autoptr(GError) e = NULL;
	if (!g_spawn_command_line_async("g4-settings update", &e))
		g_warning("%s", e->message);
}

static void on_update(GtkButton *b, App *a)
{
	(void)b; (void)a;
	open_software_update();
}

static void on_remove(GtkButton *b, App *a)
{
	(void)b;
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(win), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
					      "Remove %s?", a->name);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "You can get it again from the App Store at any time.");
	gtk_dialog_add_buttons(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL, "Remove", GTK_RESPONSE_ACCEPT, NULL);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	if (r == GTK_RESPONSE_ACCEPT)
		queue(a, TRUE);
}

/* ---- Pieces of a page ---- */

static gboolean busy_with(App *a, const char **said)
{
	if (job.app && !strcmp(job.app->package, a->package)) {
		*said = job.line;
		return TRUE;
	}
	if (g_object_get_data(G_OBJECT(win), a->package)) {
		*said = "Waiting…";
		return TRUE;
	}
	return FALSE;
}

/* The ring that fills as it installs (spins while it can't yet say how far; empty while
 * it waits its turn). */
static gboolean on_ring_draw(GtkWidget *w, cairo_t *cr, App *a)
{
	double s = MIN(gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w)), c = s / 2, r = c - 2.5;
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	GdkRGBA fg, accent;
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
	if (!gtk_style_context_lookup_color(sc, "theme_selected_bg_color", &accent))
		gdk_rgba_parse(&accent, "#0a84ff");
	cairo_set_line_width(cr, 2.6);
	cairo_arc(cr, c, c, r, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, .16);
	cairo_stroke(cr);
	gdk_cairo_set_source_rgba(cr, &accent);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	gboolean mine = job.app && !strcmp(job.app->package, a->package);
	if (mine && job.fraction >= 0) {
		cairo_arc(cr, c, c, r, -G_PI / 2, -G_PI / 2 + 2 * G_PI * MAX(job.fraction, .02));
		cairo_stroke(cr);
	} else if (mine) {
		cairo_arc(cr, c, c, r, ring_spin, ring_spin + G_PI * .6);
		cairo_stroke(cr);
	}
	/* A small square in the middle, as the Mac's. */
	cairo_rectangle(cr, c - 3, c - 3, 6, 6);
	cairo_fill(cr);
	return TRUE;
}

static void on_ring_gone(gpointer data, GObject *gone)
{
	(void)data;
	if (rings)
		g_ptr_array_remove(rings, gone);
}

static GtkWidget *ring(App *a)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, 26, 26);
	gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
	g_signal_connect(d, "draw", G_CALLBACK(on_ring_draw), a);
	if (!rings)
		rings = g_ptr_array_new();
	g_ptr_array_add(rings, d);
	g_object_weak_ref(G_OBJECT(d), on_ring_gone, NULL);
	const char *said = NULL;
	if (busy_with(a, &said) && said)
		gtk_widget_set_tooltip_text(d, said);
	return d;
}

static GtkWidget *pill(const char *text, GCallback cb, App *a, gboolean white)
{
	GtkWidget *b = gtk_button_new_with_label(text);
	gtk_style_context_add_class(gtk_widget_get_style_context(b), white ? "store-pill-white" : "store-pill");
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	if (cb)
		g_signal_connect(b, "clicked", cb, a);
	return b;
}

/* GET, OPEN, UPDATE (or INSTALLED, if it has nothing to open), or its ring while busy. */
static GtkWidget *action_now(App *a, gboolean white)
{
	const char *said = NULL;
	if (busy_with(a, &said))
		return ring(a);
	if (!installed(a->package))
		return pill("GET", G_CALLBACK(on_get), a, white);
	if (has_update(a))
		return pill("UPDATE", G_CALLBACK(on_update), a, white);
	if (a->open && *a->open)
		return pill("OPEN", G_CALLBACK(on_open), a, white);
	GtkWidget *b = pill("INSTALLED", NULL, a, white);
	gtk_widget_set_sensitive(b, FALSE);
	return b;
}

/* ...in a holder that knows its app, so it can be made again where it is. */
static GtkWidget *action(App *a, gboolean white)
{
	GtkWidget *slot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_valign(slot, GTK_ALIGN_CENTER);
	g_object_set_data(G_OBJECT(slot), "slot-app", a);
	g_object_set_data(G_OBJECT(slot), "slot-white", GINT_TO_POINTER(white));
	gtk_container_add(GTK_CONTAINER(slot), action_now(a, white));
	return slot;
}

/* Every GET, OPEN and UPDATE on the page made again (the versions known now), the rest
 * of the page as it is. */
static void refresh_actions(GtkWidget *w, gpointer u)
{
	App *a = g_object_get_data(G_OBJECT(w), "slot-app");
	if (a) {
		GList *kids = gtk_container_get_children(GTK_CONTAINER(w));
		for (GList *k = kids; k; k = k->next)
			gtk_widget_destroy(k->data);
		g_list_free(kids);
		GtkWidget *b = action_now(a, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "slot-white")));
		gtk_container_add(GTK_CONTAINER(w), b);
		gtk_widget_show_all(b);
		return;
	}
	if (GTK_IS_CONTAINER(w))
		gtk_container_foreach(GTK_CONTAINER(w), refresh_actions, u);
}

/* The app's icon from the theme, or its first letter on a coloured tile. */
static gboolean on_tile_draw(GtkWidget *w, cairo_t *cr, App *a)
{
	double s = gtk_widget_get_allocated_width(w);
	guint h = g_str_hash(a->name);
	double hue[][3] = {{.27, .45, .85}, {.85, .36, .32}, {.25, .65, .45}, {.6, .4, .8}, {.9, .6, .2}, {.2, .6, .7}};
	double *c = hue[h % G_N_ELEMENTS(hue)];
	double r = s * .22;
	cairo_new_sub_path(cr);
	cairo_arc(cr, s - r, r, r, -G_PI / 2, 0);
	cairo_arc(cr, s - r, s - r, r, 0, G_PI / 2);
	cairo_arc(cr, r, s - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, r, r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, s);
	cairo_pattern_add_color_stop_rgb(p, 0, MIN(1, c[0] + .15), MIN(1, c[1] + .15), MIN(1, c[2] + .15));
	cairo_pattern_add_color_stop_rgb(p, 1, c[0], c[1], c[2]);
	cairo_set_source(cr, p);
	cairo_fill(cr);
	cairo_pattern_destroy(p);
	PangoLayout *l = gtk_widget_create_pango_layout(w, NULL);
	g_autofree char *m = g_markup_printf_escaped("<span size='%d' weight='600'>%.1s</span>", (int)(s * .5 * PANGO_SCALE),
						     a->name);
	pango_layout_set_markup(l, m, -1);
	int tw, th;
	pango_layout_get_pixel_size(l, &tw, &th);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_move_to(cr, (s - tw) / 2, (s - th) / 2);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return TRUE;
}

static GtkWidget *icon(App *a, int size)
{
	GtkIconTheme *t = gtk_icon_theme_get_default();
	if (a->icon && gtk_icon_theme_has_icon(t, a->icon)) {
		GtkWidget *i = gtk_image_new_from_icon_name(a->icon, GTK_ICON_SIZE_DIALOG);
		gtk_image_set_pixel_size(GTK_IMAGE(i), size);
		gtk_widget_set_valign(i, GTK_ALIGN_CENTER);
		return i;
	}
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size, size);
	gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
	g_signal_connect(d, "draw", G_CALLBACK(on_tile_draw), a);
	return d;
}

static GtkWidget *label(const char *markup_fmt, const char *text, const char *css)
{
	GtkWidget *l = gtk_label_new(NULL);
	g_autofree char *m = g_markup_printf_escaped(markup_fmt, text ? text : "");
	gtk_label_set_markup(GTK_LABEL(l), m);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	if (css)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), css);
	return l;
}

/* A click anywhere on an app (but its button): its page. */
static gboolean on_app_click(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 1)
		return FALSE;
	g_autofree char *where = g_strconcat("app:", (const char *)g_object_get_data(G_OBJECT(w), "package"), NULL);
	go(where);
	return TRUE;
}

static GtkWidget *clickable(GtkWidget *child, App *a)
{
	GtkWidget *e = gtk_event_box_new();
	gtk_container_add(GTK_CONTAINER(e), child);
	g_object_set_data_full(G_OBJECT(e), "package", g_strdup(a->package), g_free);
	g_signal_connect(e, "button-press-event", G_CALLBACK(on_app_click), NULL);
	return e;
}

/* An app in a list: icon, name, its line, and its button. */
static GtkWidget *row(App *a)
{
	GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_style_context_add_class(gtk_widget_get_style_context(r), "store-row");
	gtk_box_pack_start(GTK_BOX(r), icon(a, 52), FALSE, FALSE, 0);
	GtkWidget *name = label("%s", a->name, "store-row-name");
	gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
	gtk_label_set_line_wrap(GTK_LABEL(name), FALSE);
	gtk_box_pack_start(GTK_BOX(words), name, FALSE, FALSE, 0);
	GtkWidget *blurb = label("%s", a->blurb, "store-dim");
	gtk_label_set_max_width_chars(GTK_LABEL(blurb), 34);
	gtk_label_set_lines(GTK_LABEL(blurb), 2);
	gtk_label_set_ellipsize(GTK_LABEL(blurb), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(words), blurb, FALSE, FALSE, 0);
	gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(r), words, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(r), action(a, FALSE), FALSE, FALSE, 0);
	return clickable(r, a);
}

/* Apps in two columns, as the Mac's shelves. */
static GtkWidget *grid(GPtrArray *list, guint most)
{
	GtkWidget *f = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(f), GTK_SELECTION_NONE);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(f), TRUE);
	gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(f), 2);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(f), 2);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(f), 22);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(f), 0);
	for (guint i = 0; i < list->len && (!most || i < most); i++)
		gtk_flow_box_insert(GTK_FLOW_BOX(f), row(list->pdata[i]), -1);
	return f;
}

static void free_closure_data(gpointer data, GClosure *c)
{
	(void)c;
	g_free(data);
}

static void on_see_all(GtkButton *b, gpointer where)
{
	(void)b;
	go(where);
}

/* A shelf's heading, with See All when there is more. */
static GtkWidget *heading(const char *text, const char *see_all)
{
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(h), "store-shelf");
	gtk_box_pack_start(GTK_BOX(h), label("%s", text, "store-h2"), TRUE, TRUE, 0);
	if (see_all) {
		GtkWidget *b = gtk_button_new_with_label("See All");
		gtk_style_context_add_class(gtk_widget_get_style_context(b), "store-link");
		g_signal_connect_data(b, "clicked", G_CALLBACK(on_see_all), g_strdup(see_all), free_closure_data, 0);
		gtk_box_pack_end(GTK_BOX(h), b, FALSE, FALSE, 0);
	}
	return h;
}

static GtkWidget *page_title(const char *title, const char *sub)
{
	GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_box_pack_start(GTK_BOX(b), label("%s", title, "store-h1"), FALSE, FALSE, 0);
	if (sub)
		gtk_box_pack_start(GTK_BOX(b), label("%s", sub, "store-dim"), FALSE, FALSE, 0);
	return b;
}

/* ---- Screenshots ---- */

/* An app's screenshots: store.conf's names (in the data folder) or addresses (fetched
 * once into ~/.cache/g4linux/store-screens), else NAME-1.jpg... in the data folder. */
static GPtrArray *screens_of(App *a)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *dir = g_build_filename(data_dir(), "store", "screens", NULL);
	for (char **s = a->screens; s && *s; s++) {
		if (g_str_has_prefix(*s, "https://") && !strchr(*s, '|')) {
			g_autofree char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA1, *s, -1);
			g_autofree char *name = g_strconcat("store-screens/", hash, NULL), *f = cache_path(name);
			g_ptr_array_add(out, g_strconcat("url:", *s, "|", f, NULL));
		} else if (!strchr(*s, '/')) {
			g_ptr_array_add(out, g_build_filename(dir, *s, NULL));
		}
	}
	if (!out->len && a->package) {
		const char *slash = strrchr(a->package, '/');
		const char *name = slash ? slash + 1 : a->package;
		for (int i = 1; i <= 4; i++) {
			g_autofree char *f = g_strdup_printf("%s/%s-%d.jpg", dir, name, i);
			if (!g_file_test(f, G_FILE_TEST_IS_REGULAR))
				break;
			g_ptr_array_add(out, g_strdup(f));
		}
	}
	return out;
}

static gboolean on_shot_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	GdkPixbuf *p = g_object_get_data(G_OBJECT(w), "pixbuf");
	double wd = gtk_widget_get_allocated_width(w), ht = gtk_widget_get_allocated_height(w), r = 8;
	cairo_new_sub_path(cr);
	cairo_arc(cr, wd - r - .5, r + .5, r, -G_PI / 2, 0);
	cairo_arc(cr, wd - r - .5, ht - r - .5, r, 0, G_PI / 2);
	cairo_arc(cr, r + .5, ht - r - .5, r, G_PI / 2, G_PI);
	cairo_arc(cr, r + .5, r + .5, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
	cairo_save(cr);
	cairo_clip_preserve(cr);
	if (p) {
		gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
		cairo_paint(cr);
	} else {
		cairo_set_source_rgba(cr, .5, .5, .5, .15);
		cairo_paint(cr);
	}
	cairo_restore(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .14);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	return TRUE;
}

static void shot_load(GtkWidget *d, const char *file, int height)
{
	GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(file, -1, height, TRUE, NULL);
	if (!p)
		return;
	g_object_set_data_full(G_OBJECT(d), "pixbuf", p, g_object_unref);
	gtk_widget_set_size_request(d, gdk_pixbuf_get_width(p), gdk_pixbuf_get_height(p));
	gtk_widget_queue_draw(d);
}

static void on_shot_fetched(GObject *o, GAsyncResult *r, gpointer u)
{
	GWeakRef *ref = u;
	GtkWidget *d = g_weak_ref_get(ref);
	if (g_subprocess_wait_check_finish(G_SUBPROCESS(o), r, NULL) && d) {
		const char *f = g_object_get_data(G_OBJECT(d), "file");
		g_autofree char *part = g_strconcat(f, ".part", NULL);
		if (g_rename(part, f) == 0)
			shot_load(d, f, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(d), "height")));
	}
	if (d)
		g_object_unref(d);
	g_weak_ref_clear(ref);
	g_free(ref);
}

static GtkWidget *shot(const char *what, int height)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, height * 4 / 3, height);
	g_signal_connect(d, "draw", G_CALLBACK(on_shot_draw), NULL);
	if (g_str_has_prefix(what, "url:")) {
		g_auto(GStrv) f = g_strsplit(what + 4, "|", 2);
		g_object_set_data_full(G_OBJECT(d), "file", g_strdup(f[1]), g_free);
		g_object_set_data(G_OBJECT(d), "height", GINT_TO_POINTER(height));
		if (g_file_test(f[1], G_FILE_TEST_IS_REGULAR)) {
			shot_load(d, f[1], height);
		} else if (!g_getenv("G4_STORE_OFFLINE")) {
			g_autofree char *dir = g_path_get_dirname(f[1]), *part = g_strconcat(f[1], ".part", NULL);
			g_mkdir_with_parents(dir, 0755);
			const char *argv[] = {"curl", "-fsSL", "--max-time", "30", "--max-filesize", "4000000", "-o", part,
					      f[0], NULL};
			GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
			if (p) {
				GWeakRef *ref = g_new0(GWeakRef, 1);
				g_weak_ref_init(ref, d);
				g_subprocess_wait_check_async(p, NULL, on_shot_fetched, ref);
				g_object_unref(p);
			}
		}
	} else {
		shot_load(d, what, height);
	}
	return d;
}

/* ---- The big cards ---- */

static void banner_source(cairo_t *cr, App *a, double wd, double ht)
{
	g_auto(GStrv) c = g_strsplit(a->banner ? a->banner : "#24407a;#4f7fd0", ";", -1);
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, wd, ht);
	guint n = g_strv_length(c);
	for (guint i = 0; i < n; i++) {
		GdkRGBA rgba;
		if (gdk_rgba_parse(&rgba, c[i]))
			cairo_pattern_add_color_stop_rgb(p, n > 1 ? (double)i / (n - 1) : 0, rgba.red, rgba.green, rgba.blue);
	}
	cairo_set_source(cr, p);
	cairo_pattern_destroy(p);
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

/* The featured app's card: its colours, and its first screenshot leaning in at the right. */
static gboolean on_hero_draw(GtkWidget *w, cairo_t *cr, App *a)
{
	double wd = gtk_widget_get_allocated_width(w), ht = gtk_widget_get_allocated_height(w);
	rounded(cr, 0, 0, wd, ht, 12);
	cairo_save(cr);
	cairo_clip_preserve(cr);
	banner_source(cr, a, wd, ht);
	cairo_fill(cr);
	GdkPixbuf *p = g_object_get_data(G_OBJECT(w), "pixbuf");
	if (p) {
		double pw = gdk_pixbuf_get_width(p), ph = gdk_pixbuf_get_height(p), x = wd - pw * .82, y = ht - ph * .78;
		cairo_set_source_rgba(cr, 0, 0, 0, .25);
		rounded(cr, x - 2, y - 1, pw + 4, ph + 6, 9);
		cairo_fill(cr);
		rounded(cr, x, y, pw, ph, 8);
		cairo_clip(cr);
		gdk_cairo_set_source_pixbuf(cr, p, x, y);
		cairo_paint(cr);
	}
	cairo_restore(cr);
	return FALSE;
}

static GtkWidget *hero(App *a, const char *kicker)
{
	GtkWidget *o = gtk_overlay_new(), *bg = gtk_drawing_area_new();
	gtk_widget_set_size_request(bg, -1, 236);
	g_signal_connect(bg, "draw", G_CALLBACK(on_hero_draw), a);
	g_autoptr(GPtrArray) shots = screens_of(a);
	if (shots->len && !g_str_has_prefix(shots->pdata[0], "url:")) {
		GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(shots->pdata[0], -1, 210, TRUE, NULL);
		if (p)
			g_object_set_data_full(G_OBJECT(bg), "pixbuf", p, g_object_unref);
	}
	gtk_container_add(GTK_CONTAINER(o), bg);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_container_set_border_width(GTK_CONTAINER(box), 26);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "store-hero");
	gtk_widget_set_halign(box, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(box), label("%s", kicker, "store-kicker"), FALSE, FALSE, 0);
	GtkWidget *title = label("%s", a->name, "store-hero-title");
	gtk_label_set_max_width_chars(GTK_LABEL(title), 22);
	gtk_box_pack_start(GTK_BOX(box), title, FALSE, FALSE, 0);
	GtkWidget *b = label("%s", a->blurb, NULL);
	gtk_label_set_max_width_chars(GTK_LABEL(b), 38);
	gtk_label_set_lines(GTK_LABEL(b), 4);
	gtk_label_set_ellipsize(GTK_LABEL(b), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
	GtkWidget *act_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_margin_top(act_row, 8);
	gtk_box_pack_start(GTK_BOX(act_row), action(a, TRUE), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), act_row, FALSE, FALSE, 0);
	gtk_overlay_add_overlay(GTK_OVERLAY(o), box);
	return clickable(o, a);
}

/* A smaller card: a label, its name and line, and its icon large at the right. */
static GtkWidget *card(App *a, const char *kicker)
{
	GtkWidget *c = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	gtk_style_context_add_class(gtk_widget_get_style_context(c), "store-card");
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_box_pack_start(GTK_BOX(words), label("%s", kicker, "store-kicker-dim"), FALSE, FALSE, 0);
	GtkWidget *name = label("%s", a->name, "store-card-title");
	gtk_box_pack_start(GTK_BOX(words), name, FALSE, FALSE, 0);
	GtkWidget *b = label("%s", a->blurb, "store-dim");
	gtk_label_set_max_width_chars(GTK_LABEL(b), 24);
	gtk_label_set_lines(GTK_LABEL(b), 3);
	gtk_label_set_ellipsize(GTK_LABEL(b), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(words), b, FALSE, FALSE, 0);
	GtkWidget *act_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_margin_top(act_row, 6);
	gtk_box_pack_start(GTK_BOX(act_row), action(a, FALSE), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), act_row, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(c), words, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(c), icon(a, 96), FALSE, FALSE, 0);
	return clickable(c, a);
}

/* ---- The pages ---- */

static App *find_app(const char *package)
{
	for (guint i = 0; apps && i < apps->len; i++)
		if (!strcmp(((App *)apps->pdata[i])->package, package))
			return apps->pdata[i];
	for (guint i = 0; everything && i < everything->len; i++)
		if (!strcmp(((App *)everything->pdata[i])->package, package))
			return everything->pdata[i];
	return NULL;
}

static int by_name(gconstpointer a, gconstpointer b)
{
	return g_utf8_collate((*(App *const *)a)->name, (*(App *const *)b)->name);
}

static void add(GtkWidget *w)
{
	gtk_box_pack_start(GTK_BOX(content), w, FALSE, FALSE, 0);
}

/* Discover's apps: the featured, G4 Linux's own and the games. */
static void discover_lists(GPtrArray *featured, GPtrArray *own, GPtrArray *games)
{
	for (guint i = 0; i < apps->len; i++) {
		App *a = apps->pdata[i];
		if (a->featured)
			g_ptr_array_add(featured, a);
		else if (g_str_has_prefix(a->package, "g4linux/"))
			g_ptr_array_add(own, a);
		if (!a->featured && g_str_has_prefix(a->package, "games-"))
			g_ptr_array_add(games, a);
	}
}

/* Discover's rows under the cards: built once the cards are on the screen, so a G4
 * shows the page sooner (they're most of its widgets). */
static gboolean discover_rest(gpointer gen)
{
	if (GPOINTER_TO_UINT(gen) != page_gen || !page || strcmp(page, "discover"))
		return G_SOURCE_REMOVE;         /* (another page since) */
	g_autoptr(GPtrArray) featured = g_ptr_array_new(), made = g_ptr_array_new(), own = g_ptr_array_new(),
			     games = g_ptr_array_new();
	discover_lists(featured, own, games);
	/* Made for the G4: the light and quick ones G4 Linux's team chose. */
	static const char *chosen[] = {"Browser", "Music", "Videos", "Pictures", "Photos", "Text", "Calendar", "Notes",
				       "Voice Memos", "Claude"};
	for (guint c = 0; c < G_N_ELEMENTS(chosen); c++)
		for (guint i = 0; i < apps->len; i++)
			if (!strcmp(((App *)apps->pdata[i])->name, chosen[c]))
				g_ptr_array_add(made, apps->pdata[i]);
	GtkWidget *rows[6];
	rows[0] = heading("Made for the G4", "play");
	rows[1] = grid(made, 6);
	g_ptr_array_sort(own, by_name);
	rows[2] = heading("G4 Linux's Own Apps", "own");
	rows[3] = grid(own, 6);
	rows[4] = heading("Games We Love", "play");
	rows[5] = grid(games, 6);
	for (int i = 0; i < 6; i++) {
		add(rows[i]);
		gtk_widget_show_all(rows[i]);
	}
	if (g_getenv("G4_STORE_TIMING") && started)
		g_printerr("g4-store: Discover's rows %.0f ms after starting\n", (g_get_monotonic_time() - started) / 1000.0);
	return G_SOURCE_REMOVE;
}

static gboolean on_drawn_rest(GtkWidget *w, cairo_t *cr, gpointer gen)
{
	(void)cr;
	g_signal_handler_disconnect(w, rest_hook);
	rest_hook = 0;
	g_idle_add(discover_rest, gen);
	return FALSE;
}

static void discover_page(void)
{
	g_autoptr(GPtrArray) featured = g_ptr_array_new(), own = g_ptr_array_new(), games = g_ptr_array_new();
	discover_lists(featured, own, games);
	if (featured->len)
		add(hero(featured->pdata[0], "FEATURED"));
	/* Two more beside each other: the next featured, else G4 Linux's own. */
	GtkWidget *pair = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
	gtk_box_set_homogeneous(GTK_BOX(pair), TRUE);
	guint n = 0;
	for (guint i = 1; i < featured->len && n < 2; i++, n++)
		gtk_box_pack_start(GTK_BOX(pair), card(featured->pdata[i], "FEATURED APP"), TRUE, TRUE, 0);
	static const char *ours[] = {"Calendar", "Notes", "Pictures", "Music"};
	for (guint o = 0; o < G_N_ELEMENTS(ours) && n < 2; o++)
		for (guint i = 0; i < own->len && n < 2; i++)
			if (!strcmp(((App *)own->pdata[i])->name, ours[o])) {
				gtk_box_pack_start(GTK_BOX(pair), card(own->pdata[i], "G4 LINUX'S OWN"), TRUE, TRUE, 0);
				n++;
			}
	if (n)
		add(pair);
	/* The rest once this much has been drawn. */
	if (rest_hook)
		g_signal_handler_disconnect(win, rest_hook);
	rest_hook = g_signal_connect_after(win, "draw", G_CALLBACK(on_drawn_rest), GUINT_TO_POINTER(page_gen));
}

static const char *group_title(const char *g)
{
	return !strcmp(g, "create") ? "Create" : !strcmp(g, "work") ? "Work" : !strcmp(g, "play") ? "Play" :
	       !strcmp(g, "develop") ? "Develop" : "G4 Linux's Own Apps";
}

static const char *group_words(const char *g)
{
	return !strcmp(g, "create") ? "Pictures, writing and recordings." :
	       !strcmp(g, "work") ? "Get things done: mail and the web, documents, calendars and files." :
	       !strcmp(g, "play") ? "Games, music, films and radio." :
	       !strcmp(g, "develop") ? "Write programs on your Mac." : "Made by G4 Linux, for the G4.";
}

static void group_page(const char *g)
{
	add(page_title(group_title(g), group_words(g)));
	g_autoptr(GPtrArray) list = g_ptr_array_new();
	for (guint i = 0; i < apps->len; i++) {
		App *a = apps->pdata[i];
		if (!strcmp(g, "own") ? g_str_has_prefix(a->package, "g4linux/") && !a->featured : !strcmp(group_of(a), g))
			g_ptr_array_add(list, a);
	}
	g_ptr_array_sort(list, by_name);
	add(grid(list, 0));
}

static void on_category(GtkButton *b, gpointer name)
{
	(void)b;
	g_autofree char *where = g_strconcat("cat:", (const char *)name, NULL);
	go(where);
}

static void categories_page(void)
{
	add(page_title("Categories", NULL));
	GtkWidget *f = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(f), GTK_SELECTION_NONE);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(f), TRUE);
	gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(f), 3);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(f), 3);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(f), 14);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(f), 14);
	static const struct { const char *name, *icon; } icons[] = {
		{"Music and Video", "applications-multimedia"}, {"Internet", "applications-internet"},
		{"Writing and Pictures", "applications-office"}, {"Games", "applications-games"},
		{"System", "applications-system"},
	};
	for (char **c = categories; c && *c; c++) {
		GtkWidget *b = gtk_button_new(), *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
		gtk_style_context_add_class(gtk_widget_get_style_context(b), "store-tile");
		const char *icon_name = "applications-other";
		for (guint i = 0; i < G_N_ELEMENTS(icons); i++)
			if (!strcmp(icons[i].name, *c))
				icon_name = icons[i].icon;
		GtkWidget *im = gtk_image_new_from_icon_name(icon_name, GTK_ICON_SIZE_DIALOG);
		gtk_image_set_pixel_size(GTK_IMAGE(im), 48);
		gtk_box_pack_start(GTK_BOX(box), im, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), gtk_label_new(*c), FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(b), box);
		g_signal_connect_data(b, "clicked", G_CALLBACK(on_category), g_strdup(*c), free_closure_data, 0);
		gtk_flow_box_insert(GTK_FLOW_BOX(f), b, -1);
	}
	add(f);
}

static void category_page(const char *c)
{
	add(page_title(c, NULL));
	g_autoptr(GPtrArray) list = g_ptr_array_new();
	for (guint i = 0; i < apps->len; i++) {
		App *a = apps->pdata[i];
		if (a->category && !strcmp(a->category, c))
			g_ptr_array_add(list, a);
	}
	g_ptr_array_sort(list, by_name);
	add(grid(list, 0));
}

/* What Software Update last found (System Settings keeps it): "available", "current"... */
static char *update_found(char **says, gint64 *checked)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = cache_path("software-update");
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return NULL;
	if (says)
		*says = g_key_file_get_string(k, "Check", "says", NULL);
	if (checked)
		*checked = g_key_file_get_int64(k, "Check", "checked", NULL);
	return g_key_file_get_string(k, "Check", "state", NULL);
}

static void on_check_updates(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	open_software_update();
}

static void updates_page(void)
{
	add(page_title("Updates", NULL));
	/* Software Update, first: what it last found. */
	g_autofree char *says = NULL;
	gint64 checked = 0;
	g_autofree char *state = update_found(&says, &checked);
	gboolean available = state && !strcmp(state, "available");
	GtkWidget *su = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	gtk_style_context_add_class(gtk_widget_get_style_context(su), "store-card");
	/* (g4-update's own gear comes with the Mac Look; else the theme's.) */
	GtkWidget *im = gtk_image_new_from_icon_name(
		gtk_icon_theme_has_icon(gtk_icon_theme_get_default(), "g4-update") ? "g4-update" : "system-software-update",
		GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(im), 64);
	gtk_box_pack_start(GTK_BOX(su), im, FALSE, FALSE, 0);
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(words), label("%s", available ? "An update is available for your Mac" :
					       state && !strcmp(state, "current") ? "Your Mac is up to date" :
					       "Software Update", "store-card-title"), FALSE, FALSE, 0);
	g_autofree char *line = NULL;
	if (available && says && *says)
		line = g_strdup_printf("%s Updates for G4 Linux and every app come together.", says);
	else if (state && !strcmp(state, "current"))
		line = g_strdup("Updates for G4 Linux and every app come together, with Software Update.");
	else
		line = g_strdup("Updates for G4 Linux and every app come together: Software Update looks for them.");
	gtk_box_pack_start(GTK_BOX(words), label("%s", line, "store-dim"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(su), words, TRUE, TRUE, 0);
	GtkWidget *b = pill(available ? "UPDATE" : "CHECK", G_CALLBACK(on_check_updates), NULL, FALSE);
	gtk_box_pack_end(GTK_BOX(su), b, FALSE, FALSE, 0);
	add(su);
	/* Apps that have newer versions (they come with it), then the rest installed. */
	g_autoptr(GPtrArray) newer = g_ptr_array_new(), have = g_ptr_array_new();
	for (guint i = 0; i < apps->len; i++) {
		App *a = apps->pdata[i];
		if (installed(a->package))
			g_ptr_array_add(has_update(a) ? newer : have, a);
	}
	if (newer->len) {
		add(heading("Updates for Your Apps", NULL));
		add(grid(newer, 0));
	}
	g_ptr_array_sort(have, by_name);
	add(heading("Installed", NULL));
	if (have->len)
		add(grid(have, 0));
	else if (!newer->len)
		add(label("%s", "Apps you get from the App Store are listed here.", "store-dim"));
}

static gboolean matches(App *a, char **words)
{
	g_autofree char *text = g_utf8_strdown(a->name, -1), *more = g_utf8_strdown(a->blurb ? a->blurb : "", -1),
			*pkg = g_utf8_strdown(a->package, -1);
	for (char **w = words; *w; w++)
		if (**w && !strstr(text, *w) && !strstr(more, *w) && !strstr(pkg, *w))
			return FALSE;
	return TRUE;
}

static void search_page(void)
{
	g_autofree char *q = g_utf8_strdown(gtk_entry_get_text(GTK_ENTRY(search)), -1);
	g_auto(GStrv) words = g_strsplit_set(g_strstrip(q), " \t", -1);
	g_autofree char *title = g_strdup_printf("Results for “%s”", gtk_entry_get_text(GTK_ENTRY(search)));
	add(page_title(title, NULL));
	g_autoptr(GPtrArray) list = g_ptr_array_new(), more = g_ptr_array_new();
	for (guint i = 0; i < apps->len; i++)
		if (matches(apps->pdata[i], words))
			g_ptr_array_add(list, apps->pdata[i]);
	if (list->len)
		add(grid(list, 0));
	/* Then everything else in the repository: libraries and tools by their package names. */
	for (guint i = 0; everything && i < everything->len && more->len < 60; i++) {
		App *a = everything->pdata[i];
		gboolean shelved = FALSE;
		for (guint j = 0; j < apps->len && !shelved; j++)
			shelved = !strcmp(((App *)apps->pdata[j])->package, a->package);
		if (!shelved && matches(a, words))
			g_ptr_array_add(more, a);
	}
	if (more->len) {
		add(heading("More in G4 Linux's Repository", NULL));
		add(grid(more, 0));
	}
	if (!list->len && !more->len)
		add(label("%s", everything ? "Nothing found." : "Looking through G4 Linux's repository…", "store-dim"));
}

/* Where it comes from: G4 Linux's own, or the project that makes it (its homepage, from
 * the repository's metadata). */
static char *made_by(App *a, char **license)
{
	if (g_str_has_prefix(a->package, "g4linux/"))
		return g_strdup("Built by G4 Linux");
	Info *i = info_of(a->package);
	const char *repos = g_getenv("G4_STORE_REPOS");
	char *home = NULL;
	if (i && i->version) {
		const char *names[] = {"gentoo", "g4linux"};
		for (guint r = 0; r < 2 && !home; r++) {
			g_autofree char *f = g_strdup_printf("%s/%s/metadata/md5-cache/%s-%s", repos && *repos ? repos : "/var/db/repos",
							     names[r], a->package, i->version);
			g_autofree char *text = NULL;
			if (!g_file_get_contents(f, &text, NULL, NULL))
				continue;
			g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
			for (char **l = lines; *l; l++) {
				if (g_str_has_prefix(*l, "HOMEPAGE=")) {
					g_auto(GStrv) urls = g_strsplit(*l + 9, " ", 2);
					home = g_strdup(urls[0]);
				} else if (g_str_has_prefix(*l, "LICENSE=") && license && !*license) {
					*license = g_strdup(*l + 8);
				}
			}
		}
	}
	if (home) {
		/* Just the site: "https://www.videolan.org/vlc/" is videolan.org. */
		g_autofree char *h = home;
		const char *s = strstr(h, "://");
		s = s ? s + 3 : h;
		if (g_str_has_prefix(s, "www."))
			s += 4;
		g_autofree char *site = g_strndup(s, strcspn(s, "/"));
		return g_strdup_printf("From %s, built for the G4 by G4 Linux", site);
	}
	return g_strdup("From the Gentoo project, built for the G4 by G4 Linux");
}

static void info_row(GtkWidget *grid_w, int row_i, const char *what, const char *value)
{
	GtkWidget *k = label("%s", what, "store-dim"), *v = label("%s", value, NULL);
	gtk_label_set_selectable(GTK_LABEL(v), TRUE);
	gtk_grid_attach(GTK_GRID(grid_w), k, 0, row_i, 1, 1);
	gtk_grid_attach(GTK_GRID(grid_w), v, 1, row_i, 1, 1);
}

static void on_back(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	go(before_app ? before_app : "discover");
}

static void app_page(const char *package)
{
	App *a = find_app(package);
	GtkWidget *back = gtk_button_new_with_label("‹ Back");
	gtk_style_context_add_class(gtk_widget_get_style_context(back), "store-link");
	gtk_widget_set_halign(back, GTK_ALIGN_START);
	g_signal_connect(back, "clicked", G_CALLBACK(on_back), NULL);
	add(back);
	if (!a) {
		add(label("%s", "This app isn't in the App Store now.", "store-dim"));
		return;
	}
	char *license = NULL;
	g_autofree char *by = made_by(a, &license);
	Info *i = info_of(a->package);
	if (i && i->license && !license)
		license = g_strdup(i->license);
	/* Its icon, name, line and button. */
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 22);
	gtk_box_pack_start(GTK_BOX(top), icon(a, 128), FALSE, FALSE, 0);
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
	gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(words), label("%s", a->name, "store-h1"), FALSE, FALSE, 0);
	GtkWidget *blurb = label("%s", a->blurb, "store-lead");
	gtk_label_set_max_width_chars(GTK_LABEL(blurb), 50);
	gtk_box_pack_start(GTK_BOX(words), blurb, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), label("%s", by, "store-dim"), FALSE, FALSE, 0);
	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_top(buttons, 8);
	gtk_box_pack_start(GTK_BOX(buttons), action(a, FALSE), FALSE, FALSE, 0);
	const char *said = NULL;
	if (installed(a->package) && !core(a->package) && !busy_with(a, &said)) {
		GtkWidget *r = gtk_button_new_with_label("Remove…");
		gtk_style_context_add_class(gtk_widget_get_style_context(r), "store-link");
		g_signal_connect(r, "clicked", G_CALLBACK(on_remove), a);
		gtk_box_pack_start(GTK_BOX(buttons), r, FALSE, FALSE, 0);
	}
	if (busy_with(a, &said) && said)
		gtk_box_pack_start(GTK_BOX(buttons), label("%s", said, "store-dim"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), buttons, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), words, TRUE, TRUE, 0);
	add(top);
	/* Its screenshots, side by side. */
	g_autoptr(GPtrArray) shots = screens_of(a);
	if (shots->len) {
		GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
		gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
		gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(sw), 300);
		GtkWidget *row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
		for (guint s = 0; s < shots->len; s++)
			gtk_box_pack_start(GTK_BOX(row_box), shot(shots->pdata[s], 290), FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(sw), row_box);
		add(sw);
	}
	/* Information, as the Mac's. */
	add(heading("Information", NULL));
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(g), 24);
	gtk_grid_set_row_spacing(GTK_GRID(g), 6);
	int r = 0;
	info_row(g, r++, "Made by", g_str_has_prefix(a->package, "g4linux/") ? "G4 Linux" : by + strlen("From "));
	if (a->category)
		info_row(g, r++, "Category", a->category);
	if (i && i->size > 0) {
		g_autofree char *size = g_format_size(i->size), *with = g_strdup_printf("%s (and what it needs)", size);
		info_row(g, r++, "Size", with);
	}
	g_autofree char *have = installed_version(a->package);
	if (i && i->version) {
		g_autofree char *v = have && vercmp(i->version, have) > 0 ? g_strdup_printf("%s (this Mac has %s)", i->version, have)
								     : g_strdup(i->version);
		info_row(g, r++, "Version", v);
	} else if (have) {
		info_row(g, r++, "Version", have);
	}
	if (license)
		info_row(g, r++, "Licence", license);
	info_row(g, r++, "Package", a->package);
	add(g);
	g_free(license);
}

static void show_page(void)
{
	page_gen++;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(content));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_clear_pointer(&apps_shown, g_ptr_array_unref);
	if (!strcmp(page, "discover"))
		discover_page();
	else if (!strcmp(page, "categories"))
		categories_page();
	else if (!strcmp(page, "updates"))
		updates_page();
	else if (!strcmp(page, "search"))
		search_page();
	else if (g_str_has_prefix(page, "cat:"))
		category_page(page + 4);
	else if (g_str_has_prefix(page, "app:"))
		app_page(page + 4);
	else
		group_page(page);
	gtk_widget_show_all(content);
	/* The Updates row's count: what Software Update last found. */
	g_autofree char *state = update_found(NULL, NULL);
	gtk_widget_set_visible(updates_badge, state && !strcmp(state, "available"));
}

/* ---- What is installing (along the bottom) ---- */

static gboolean act_pulse(gpointer u)
{
	(void)u;
	gtk_progress_bar_pulse(GTK_PROGRESS_BAR(act.bar));
	return G_SOURCE_CONTINUE;
}

static void show_activity(void)
{
	if (!act.revealer)
		return;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(act.icon_box));
	gboolean same = job.app && g_object_get_data(G_OBJECT(act.icon_box), "package") &&
			!strcmp(g_object_get_data(G_OBJECT(act.icon_box), "package"), job.app->package);
	if (!same) {      /* its icon draws from the job's own copy: gone with the job */
		for (GList *k = kids; k; k = k->next)
			gtk_widget_destroy(k->data);
		g_object_set_data_full(G_OBJECT(act.icon_box), "package", job.app ? g_strdup(job.app->package) : NULL, g_free);
		if (job.app) {
			GtkWidget *i = icon(job.app, 32);
			gtk_widget_show(i);
			gtk_box_pack_start(GTK_BOX(act.icon_box), i, FALSE, FALSE, 0);
		}
	}
	g_list_free(kids);
	gtk_revealer_set_reveal_child(GTK_REVEALER(act.revealer), job.app != NULL);
	if (!job.app) {
		if (act.pulse)
			g_source_remove(act.pulse), act.pulse = 0;
		return;
	}
	g_autofree char *title = g_markup_printf_escaped(job.removing ? "<b>Removing %s</b>" : "<b>Installing %s</b>", job.app->name);
	gtk_label_set_markup(GTK_LABEL(act.name), title);
	gtk_label_set_text(GTK_LABEL(act.status), job.line ? job.line : "");
	if (job.fraction >= 0) {
		if (act.pulse)
			g_source_remove(act.pulse), act.pulse = 0;
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(act.bar), job.fraction);
	} else if (!act.pulse) {
		act.pulse = g_timeout_add(150, act_pulse, NULL);
	}
	/* Whatever waits its turn. */
	GString *next = g_string_new(NULL);
	guint n = g_queue_get_length(&waiting), i = 0;
	for (GList *l = waiting.head; l; l = l->next, i++) {
		App *w = l->data;
		if (i == 3) {
			g_string_append_printf(next, " and %u more", n - 3);
			break;
		}
		if (i)
			g_string_append(next, i == n - 1 ? " and " : ", ");
		g_string_append(next, w->name);
	}
	if (n)
		g_string_prepend(next, "Then: ");
	gtk_label_set_text(GTK_LABEL(act.next), next->str);
	gtk_widget_set_visible(act.next, n > 0);
	g_string_free(next, TRUE);
}

static GtkWidget *activity_bar(void)
{
	act.revealer = gtk_revealer_new();
	gtk_revealer_set_transition_type(GTK_REVEALER(act.revealer), GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
	gtk_revealer_set_transition_duration(GTK_REVEALER(act.revealer), 180);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "store-activity");
	act.icon_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_valign(act.icon_box, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(box), act.icon_box, FALSE, FALSE, 0);
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
	act.name = gtk_label_new(NULL);
	act.status = gtk_label_new(NULL);
	act.next = gtk_label_new(NULL);
	GtkWidget *labels[] = {act.name, act.status, act.next};
	for (guint i = 0; i < G_N_ELEMENTS(labels); i++) {
		gtk_label_set_xalign(GTK_LABEL(labels[i]), 0);
		gtk_label_set_ellipsize(GTK_LABEL(labels[i]), PANGO_ELLIPSIZE_END);
	}
	gtk_style_context_add_class(gtk_widget_get_style_context(act.status), "store-dim");
	gtk_style_context_add_class(gtk_widget_get_style_context(act.next), "store-dim");
	gtk_widget_set_no_show_all(act.next, TRUE);
	act.bar = gtk_progress_bar_new();
	gtk_progress_bar_set_pulse_step(GTK_PROGRESS_BAR(act.bar), 0.08);
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_box_pack_start(GTK_BOX(top), act.name, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), act.status, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(words), top, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), act.bar, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), act.next, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), words, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(act.revealer), box);
	return act.revealer;
}

/* Closing the window while it works lets it finish out of sight: opening the App
 * Store again shows it still at work. */
static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	if (!job.app && g_queue_is_empty(&waiting))
		return FALSE;
	gtk_widget_hide(w);
	return TRUE;
}

/* ---- The window ---- */

static gboolean on_first_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)cr; (void)u;
	g_signal_handlers_disconnect_by_func(w, on_first_draw, NULL);
	g_printerr("g4-store: shown %.0f ms after starting\n", (g_get_monotonic_time() - started) / 1000.0);
	return FALSE;
}

static void go(const char *where)
{
	if (page && !strcmp(page, where))
		return;
	if (g_str_has_prefix(where, "app:") && page && !g_str_has_prefix(page, "app:")) {
		g_free(before_app);
		before_app = g_strdup(page);
	}
	g_free(page);
	page = g_strdup(where);
	/* The sidebar marks where it is (an app's page: where it came from). */
	const char *mark = g_str_has_prefix(where, "app:") ? before_app : where;
	if (!mark)
		mark = "discover";
	if (g_str_has_prefix(mark, "cat:"))
		mark = "categories";
	if (!strcmp(mark, "own"))
		mark = "discover";
	/* (Search results: none of them.) */
	GtkListBoxRow *row = NULL;
	for (int i = 0; !row; i++) {
		GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(sidebar), i);
		if (!r)
			break;
		if (!strcmp(g_object_get_data(G_OBJECT(r), "page"), mark))
			row = r;
	}
	g_object_set_data(G_OBJECT(sidebar), "quiet", GINT_TO_POINTER(1));
	if (row)
		gtk_list_box_select_row(GTK_LIST_BOX(sidebar), row);
	else
		gtk_list_box_unselect_all(GTK_LIST_BOX(sidebar));
	g_object_set_data(G_OBJECT(sidebar), "quiet", NULL);
	gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller)), 0);
	show_page();
}

static void on_side(GtkListBox *lb, GtkListBoxRow *r, gpointer u)
{
	(void)lb; (void)u;
	if (!r || g_object_get_data(G_OBJECT(sidebar), "quiet"))
		return;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	go(g_object_get_data(G_OBJECT(r), "page"));
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)u;
	const char *q = gtk_entry_get_text(GTK_ENTRY(e));
	/* (Where it was before the search, to go back to when the search is cleared.) */
	static char *before_search;
	if (!*q) {
		g_autofree char *back = g_steal_pointer(&before_search);
		if (page && !strcmp(page, "search"))
			go(back && !g_str_has_prefix(back, "app:") ? back : "discover");
		return;
	}
	fetch_everything();
	if (page && strcmp(page, "search")) {
		g_free(before_search);
		before_search = g_strdup(page);
	}
	if (page && !strcmp(page, "search"))
		show_page();
	else
		go("search");
}

static GtkWidget *side(const char *title, const char *where, const char *icon_name)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	GtkWidget *im = gtk_image_new_from_icon_name(icon_name, GTK_ICON_SIZE_LARGE_TOOLBAR);
	gtk_image_set_pixel_size(GTK_IMAGE(im), 20);
	gtk_box_pack_start(GTK_BOX(box), im, FALSE, FALSE, 0);
	GtkWidget *l = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
	GtkWidget *r = gtk_list_box_row_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(r), "store-side-row");
	gtk_container_add(GTK_CONTAINER(r), box);
	g_object_set_data_full(G_OBJECT(r), "page", g_strdup(where), g_free);
	gtk_list_box_insert(GTK_LIST_BOX(sidebar), r, -1);
	return box;
}

/* The Mac's look, in the theme's colours (Light and Dark both). */
static const char *CSS =
	".store-side { background: alpha(@theme_fg_color, 0.05); border-right: 1px solid alpha(@theme_fg_color, 0.12); }"
	".store-side list { background: transparent; }"
	".store-side-row { padding: 7px 14px; font-size: 15px; }"
	".store-side-row:selected { background: alpha(@theme_fg_color, 0.12); color: @theme_fg_color; }"
	".store-side-row:selected image, .store-side-row:selected label { color: @theme_fg_color; }"
	".store-side-row image { color: alpha(@theme_fg_color, 0.6); }"
	".store-badge { background: #ff3b30; color: white; border-radius: 9px; padding: 0 6px; font-size: 11px; font-weight: 700; }"
	".store-content { padding: 22px 26px 26px; }"
	".store-h1 { font-size: 26px; font-weight: 700; }"
	".store-h2 { font-size: 19px; font-weight: 700; }"
	".store-lead { font-size: 15px; }"
	".store-dim { color: alpha(@theme_fg_color, 0.6); }"
	".store-shelf { margin-top: 12px; padding-top: 12px; border-top: 1px solid alpha(@theme_fg_color, 0.12); }"
	".store-row { padding: 10px 0; border-bottom: 1px solid alpha(@theme_fg_color, 0.08); }"
	".store-row-name { font-size: 14px; }"
	".store-pill, .store-pill-white { border-radius: 14px; padding: 1px 15px; min-height: 22px; font-size: 12px;"
	"  font-weight: 700; background-image: none; border: none; box-shadow: none; }"
	".store-pill { background-color: alpha(@theme_fg_color, 0.08); }"
	".store-pill label { color: @theme_selected_bg_color; }"
	".store-pill:hover { background-color: alpha(@theme_fg_color, 0.14); }"
	".store-pill:disabled label { color: alpha(@theme_fg_color, 0.45); }"
	".store-pill-white { background-color: rgba(255,255,255,0.92); }"
	".store-pill-white label { color: #0a5fd8; }"
	".store-pill-white:hover { background-color: white; }"
	".store-link { background: none; border: none; box-shadow: none; padding: 2px 4px; min-height: 0; }"
	".store-link label { color: @theme_selected_bg_color; }"
	".store-hero label { color: white; text-shadow: 0 1px 2px alpha(black, 0.3); }"
	".store-kicker { font-size: 11px; font-weight: 700; letter-spacing: 1px; color: alpha(white, 0.85); }"
	".store-hero-title { font-size: 28px; font-weight: 700; }"
	".store-hero .store-pill-white label { color: #0a5fd8; text-shadow: none; }"
	".store-hero .store-pill-white:disabled label { color: alpha(#0a5fd8, 0.5); }"
	".store-card { background: alpha(@theme_fg_color, 0.045); border-radius: 12px; padding: 18px 20px; }"
	".store-kicker-dim { font-size: 11px; font-weight: 700; letter-spacing: 1px; color: alpha(@theme_fg_color, 0.55); }"
	".store-card-title { font-size: 19px; font-weight: 700; }"
	".store-tile { border-radius: 12px; padding: 16px; background-image: none; box-shadow: none;"
	"  background-color: alpha(@theme_fg_color, 0.045); border: none; }"
	".store-tile:hover { background-color: alpha(@theme_fg_color, 0.09); }"
	".store-activity { padding: 10px 26px 12px; border-top: 1px solid alpha(@theme_fg_color, 0.12);"
	"  background: alpha(@theme_fg_color, 0.03); }";

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win,
 * and under any other theme no window of ours goes black for want of a name. */
static void g4_colour_fallback(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

/* ---- The menu bar's menus (g4menu.h): each item an action of the App Store's ---- */

static void a_close(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; if (win) gtk_window_close(GTK_WINDOW(win)); }
static void a_search(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(search); }
static void a_go(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)u; go(g_variant_get_string(v, NULL)); }

static const GActionEntry actions[] = {
	{"close", a_close, NULL, NULL, NULL, {0}}, {"search", a_search, NULL, NULL, NULL, {0}},
	{"go", a_go, "s", NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"App Store", NULL, NULL},
	{"Hide App Store", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit App Store", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"Close", "app.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL}, {"Search", "app.search", "<Primary>f"},
	{"Store", NULL, NULL},
	{"Discover", "app.go::discover", "<Primary>1"}, {"Create", "app.go::create", "<Primary>2"},
	{"Work", "app.go::work", "<Primary>3"}, {"Play", "app.go::play", "<Primary>4"},
	{"Develop", "app.go::develop", "<Primary>5"}, {"Categories", "app.go::categories", "<Primary>6"},
	{"-", NULL, NULL}, {"Updates", "app.go::updates", "<Primary>7"},
};

static void activate(GtkApplication *app, gpointer u)
{
	char **start = u;
	if (win) {
		gtk_window_present(GTK_WINDOW(win));
		return;
	}
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	load_store();
	g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	win = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(win), "App Store");
	gtk_window_set_role(GTK_WINDOW(win), "g4-store");
	gtk_window_set_icon_name(GTK_WINDOW(win), "system-software-install");
	GdkMonitor *mon = gdk_display_get_monitor(gdk_display_get_default(), 0);
	GdkRectangle geo = {0, 0, 1024, 768};
	if (mon)
		gdk_monitor_get_workarea(mon, &geo);
	gtk_window_set_default_size(GTK_WINDOW(win), MIN(940, geo.width - 30), MIN(640, geo.height - 40));
	gtk_window_set_position(GTK_WINDOW(win), GTK_WIN_POS_CENTER);

	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_container_add(GTK_CONTAINER(win), outer);
	GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_style_context_add_class(gtk_widget_get_style_context(left), "store-side");
	gtk_widget_set_size_request(left, 196, -1);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_widget_set_margin_start(search, 14);
	gtk_widget_set_margin_end(search, 14);
	gtk_widget_set_margin_top(search, 14);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_start(GTK_BOX(left), search, FALSE, FALSE, 0);
	sidebar = gtk_list_box_new();
	side("Discover", "discover", "starred-symbolic");
	side("Create", "create", "applications-graphics-symbolic");
	side("Work", "work", "mail-send-symbolic");
	side("Play", "play", "applications-games-symbolic");
	side("Develop", "develop", "applications-engineering-symbolic");
	side("Categories", "categories", "view-grid-symbolic");
	GtkWidget *up = side("Updates", "updates", "software-update-available-symbolic");
	updates_badge = gtk_label_new("1");
	gtk_style_context_add_class(gtk_widget_get_style_context(updates_badge), "store-badge");
	gtk_widget_set_valign(updates_badge, GTK_ALIGN_CENTER);
	gtk_widget_set_no_show_all(updates_badge, TRUE);
	gtk_box_pack_end(GTK_BOX(up), updates_badge, FALSE, FALSE, 0);
	g_signal_connect(sidebar, "row-selected", G_CALLBACK(on_side), NULL);
	gtk_box_pack_start(GTK_BOX(left), sidebar, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(outer), left, FALSE, FALSE, 0);

	scroller = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
	gtk_style_context_add_class(gtk_widget_get_style_context(content), "store-content");
	gtk_container_add(GTK_CONTAINER(scroller), content);
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(right), scroller, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(right), activity_bar(), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), right, TRUE, TRUE, 0);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete), NULL);

	if (g_getenv("G4_STORE_TIMING"))
		g_signal_connect_after(win, "draw", G_CALLBACK(on_first_draw), NULL);
	gtk_widget_show_all(win);
	go(start[1] && *start[1] ? start[1] : "discover");
	if (start[0] && *start[0])
		gtk_entry_set_text(GTK_ENTRY(search), start[0]);
	/* Then, while it's shown: the repository's list (sizes, versions, updates), and the
	 * website's newest shelves. */
	g_idle_add(start_index, NULL);
	if (!g_getenv("G4_STORE_OFFLINE"))
		fetch_store();
}

int main(int argc, char **argv)
{
	static char *start[2];          /* the search, and the page to start on */
	started = g_get_monotonic_time();
	int keep = 1;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--search") && i + 1 < argc)
			start[0] = argv[++i];
		else if (!strcmp(argv[i], "--page") && i + 1 < argc)
			start[1] = argv[++i];
		else
			argv[keep++] = argv[i];
	}
	argc = keep;
	GtkApplication *app = gtk_application_new("org.g4linux.Store", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), start);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
