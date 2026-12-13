/*
 * g4-store: the App Store. Finds, installs and removes software from G4 Linux's
 * repository, with the `g4` command underneath (as root through pkexec, which asks
 * for the owner's password). Its shelves come from store.conf: G4 Linux's website
 * serves the latest, and a copy comes with the system for when the Mac is offline.
 * Featured apps (the Mac Look, Help Improve G4 Linux) are banners at the top; the
 * search box also looks through everything in the repository.
 *
 *   g4-store [--search WORDS]
 */
#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <glob.h>
#include <string.h>

#define DATA "/usr/share/g4linux"
#define STORE_URL "https://g4linux.com/store.conf"

typedef struct {
	char *name, *package, *blurb, *icon, *open, *category, *banner;
	gboolean featured, curated;
} App;

static GtkWidget *win, *sidebar, *content, *search, *scroller;
static GPtrArray *apps;          /* the shelves (store.conf) */
static GPtrArray *everything;    /* the whole repository (g4 catalogue), once fetched */
static gboolean everything_asked;
static char **categories;
static char *page = NULL;        /* "featured", a category, "installed" or "search" */

/* The one install or removal at a time. The job and the queue keep their own copies
 * of the apps: the shelves are reloaded when the website's arrive. */
static struct {
	App *app;
	gboolean removing;
	GSubprocess *proc;
	GDataInputStream *out;
	char *line;
	double fraction;         /* how far, 0 to 1; below 0 while not yet known */
	GtkWidget *row_status;   /* the app's status line on the page showing, if any */
} job;
static GQueue waiting = G_QUEUE_INIT;

/* What is installing, along the bottom of the window, whichever page shows. */
static struct {
	GtkWidget *revealer, *icon_box, *name, *status, *bar, *next;
	guint pulse;
} act;

static void show_page(void);
static void show_activity(void);

/* ---- The shelves ---- */

static void app_free(App *a)
{
	g_free(a->name); g_free(a->package); g_free(a->blurb); g_free(a->icon);
	g_free(a->open); g_free(a->category); g_free(a->banner);
	g_free(a);
}

static App *app_dup(const App *a)
{
	App *c = g_new0(App, 1);
	c->name = g_strdup(a->name); c->package = g_strdup(a->package); c->blurb = g_strdup(a->blurb);
	c->icon = g_strdup(a->icon); c->open = g_strdup(a->open); c->category = g_strdup(a->category);
	c->banner = g_strdup(a->banner);
	c->featured = a->featured; c->curated = a->curated;
	return c;
}

static char *cache_file(void)
{
	return g_build_filename(g_get_user_cache_dir(), "g4linux", "store.conf", NULL);
}

static void load_store(void)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *cached = cache_file();
	if (!g_key_file_load_from_file(k, cached, G_KEY_FILE_NONE, NULL) &&
	    !g_key_file_load_from_file(k, DATA "/shell/store.conf", G_KEY_FILE_NONE, NULL))
		g_warning("no store.conf");
	if (apps)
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
		a->featured = g_key_file_get_boolean(k, *g, "featured", NULL);
		a->curated = TRUE;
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
		g_autofree char *dest = cache_file();
		if (g_key_file_load_from_file(k, part, G_KEY_FILE_NONE, NULL) && g_rename(part, dest) == 0) {
			load_store();
			if (strcmp(page, "search"))
				show_page();
			return;
		}
	}
	g_unlink(part);
}

static void fetch_store(void)
{
	g_autofree char *dest = cache_file(), *dir = g_path_get_dirname(dest);
	g_mkdir_with_parents(dir, 0755);
	char *part = g_strconcat(dest, ".part", NULL);
	const char *argv[] = {"curl", "-fsSL", "--max-time", "20", "-o", part, STORE_URL, NULL};
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	if (p)
		g_subprocess_wait_check_async(p, NULL, on_store_fetched, part);
	else
		g_free(part);
}

/* Everything in the repository, for searching: g4 catalogue's lines. */
static void on_catalogue(GObject *o, GAsyncResult *r, gpointer u)
{
	(void)u;
	g_autofree char *out = NULL;
	if (!g_subprocess_communicate_utf8_finish(G_SUBPROCESS(o), r, &out, NULL, NULL) || !out)
		return;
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
	if (page && !strcmp(page, "search"))
		show_page();
}

static void fetch_everything(void)
{
	if (everything_asked)
		return;
	everything_asked = TRUE;
	const char *argv[] = {"g4", "catalogue", NULL};
	GSubprocess *p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
	if (p)
		g_subprocess_communicate_utf8_async(p, NULL, NULL, on_catalogue, NULL);
}

/* Installed? Portage keeps a folder for each installed package. */
static gboolean installed(const char *package)
{
	g_autofree char *pattern = g_strdup_printf("/var/db/pkg/%s-[0-9]*", package);
	glob_t g;
	gboolean yes = glob(pattern, GLOB_NOSORT, NULL, &g) == 0 && g.gl_pathc > 0;
	globfree(&g);
	return yes;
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
		if (job.row_status)
			gtk_label_set_text(GTK_LABEL(job.row_status), said);
	}
	if (said || f >= 0)
		show_activity();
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

/* ---- What the shelves look like ---- */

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

/* Get, Open, Installed, or what is happening now. */
static GtkWidget *action(App *a, gboolean on_banner, GtkWidget **status)
{
	const char *said = NULL;
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	if (busy_with(a, &said)) {
		GtkWidget *spin = gtk_spinner_new();
		gtk_spinner_start(GTK_SPINNER(spin));
		gtk_box_pack_start(GTK_BOX(box), spin, FALSE, FALSE, 0);
		if (status && said)
			gtk_label_set_text(GTK_LABEL(*status), said);
		if (status && job.app && !strcmp(job.app->package, a->package)) {
			if (job.row_status)
				g_object_remove_weak_pointer(G_OBJECT(job.row_status), (gpointer *)&job.row_status);
			job.row_status = *status;
			g_object_add_weak_pointer(G_OBJECT(job.row_status), (gpointer *)&job.row_status);
		}
		return box;
	}
	gboolean have = installed(a->package);
	GtkWidget *b;
	if (!have) {
		b = gtk_button_new_with_label("Get");
		g_signal_connect(b, "clicked", G_CALLBACK(on_get), a);
	} else if (a->open && *a->open) {
		b = gtk_button_new_with_label("Open");
		g_signal_connect(b, "clicked", G_CALLBACK(on_open), a);
	} else {
		b = gtk_button_new_with_label("Installed");
		gtk_widget_set_sensitive(b, FALSE);
	}
	gtk_style_context_add_class(gtk_widget_get_style_context(b), on_banner ? "store-banner-get" : "store-get");
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	gtk_box_pack_end(GTK_BOX(box), b, FALSE, FALSE, 0);
	if (have && !core(a->package) && (!strcmp(page, "installed") || on_banner)) {
		GtkWidget *r = gtk_button_new_with_label("Remove");
		gtk_style_context_add_class(gtk_widget_get_style_context(r), on_banner ? "store-banner-get" : "store-remove");
		gtk_widget_set_valign(r, GTK_ALIGN_CENTER);
		g_signal_connect(r, "clicked", G_CALLBACK(on_remove), a);
		gtk_box_pack_end(GTK_BOX(box), r, FALSE, FALSE, 0);
	}
	return box;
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

static GtkWidget *row(App *a)
{
	GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12), *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_style_context_add_class(gtk_widget_get_style_context(r), "store-row");
	gtk_box_pack_start(GTK_BOX(r), icon(a, 44), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), label("<b>%s</b>", a->name, NULL), FALSE, FALSE, 0);
	GtkWidget *blurb = label("%s", a->blurb, "dim-label");
	gtk_label_set_max_width_chars(GTK_LABEL(blurb), 60);
	gtk_label_set_lines(GTK_LABEL(blurb), 2);
	gtk_label_set_ellipsize(GTK_LABEL(blurb), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(words), blurb, FALSE, FALSE, 0);
	GtkWidget *status = label("%s", "", "store-status");
	gtk_box_pack_start(GTK_BOX(words), status, FALSE, FALSE, 0);
	gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(r), words, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(r), action(a, FALSE, &status), FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(status, !*gtk_label_get_text(GTK_LABEL(status)));
	return r;
}

/* ---- What is installing ---- */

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
			GtkWidget *i = icon(job.app, 36);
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
	gtk_style_context_add_class(gtk_widget_get_style_context(act.status), "store-status");
	gtk_style_context_add_class(gtk_widget_get_style_context(act.next), "dim-label");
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

/* A featured app: a banner in its own colours. */
static gboolean on_banner_draw(GtkWidget *w, cairo_t *cr, App *a)
{
	double wd = gtk_widget_get_allocated_width(w), ht = gtk_widget_get_allocated_height(w), r = 12;
	g_auto(GStrv) c = g_strsplit(a->banner ? a->banner : "#2b4a8a;#4f7fd0", ";", -1);
	cairo_new_sub_path(cr);
	cairo_arc(cr, wd - r, r, r, -G_PI / 2, 0);
	cairo_arc(cr, wd - r, ht - r, r, 0, G_PI / 2);
	cairo_arc(cr, r, ht - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, r, r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, wd, ht);
	guint n = g_strv_length(c);
	for (guint i = 0; i < n; i++) {
		GdkRGBA rgba;
		if (gdk_rgba_parse(&rgba, c[i]))
			cairo_pattern_add_color_stop_rgb(p, n > 1 ? (double)i / (n - 1) : 0, rgba.red, rgba.green, rgba.blue);
	}
	cairo_set_source(cr, p);
	cairo_fill(cr);
	cairo_pattern_destroy(p);
	return FALSE;
}

static GtkWidget *banner(App *a)
{
	GtkWidget *o = gtk_overlay_new(), *bg = gtk_drawing_area_new();
	gtk_widget_set_size_request(bg, -1, 128);
	g_signal_connect(bg, "draw", G_CALLBACK(on_banner_draw), a);
	gtk_container_add(GTK_CONTAINER(o), bg);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_container_set_border_width(GTK_CONTAINER(box), 18);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "store-banner");
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_box_pack_start(GTK_BOX(top), label("<span size='19000' weight='700'>%s</span>", a->name, NULL), TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(top), action(a, TRUE, NULL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), top, FALSE, FALSE, 0);
	GtkWidget *b = label("%s", a->blurb, NULL);
	gtk_label_set_max_width_chars(GTK_LABEL(b), 70);
	gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
	const char *said = NULL;
	if (busy_with(a, &said) && said)
		gtk_box_pack_start(GTK_BOX(box), label("<small>%s</small>", said, NULL), FALSE, FALSE, 0);
	gtk_overlay_add_overlay(GTK_OVERLAY(o), box);
	return o;
}

static GtkWidget *heading(const char *text)
{
	GtkWidget *l = label("<span size='15000' weight='700'>%s</span>", text, NULL);
	gtk_widget_set_margin_top(l, 6);
	return l;
}

static void add_rows(GtkWidget *box, GPtrArray *list)
{
	GtkWidget *lb = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(lb), GTK_SELECTION_NONE);
	gtk_style_context_add_class(gtk_widget_get_style_context(lb), "store-list");
	for (guint i = 0; i < list->len; i++)
		gtk_list_box_insert(GTK_LIST_BOX(lb), row(list->pdata[i]), -1);
	gtk_box_pack_start(GTK_BOX(box), lb, FALSE, FALSE, 0);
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

static void show_page(void)
{
	double at = gtk_adjustment_get_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller)));
	GList *kids = gtk_container_get_children(GTK_CONTAINER(content));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_autoptr(GPtrArray) list = g_ptr_array_new();
	if (!strcmp(page, "featured")) {
		for (guint i = 0; i < apps->len; i++)
			if (((App *)apps->pdata[i])->featured)
				gtk_box_pack_start(GTK_BOX(content), banner(apps->pdata[i]), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(content), heading("Made for the G4"), FALSE, FALSE, 0);
		for (guint i = 0; i < apps->len; i++) {
			App *a = apps->pdata[i];
			if (!a->featured && a->category && list->len < 6 && (!strcmp(a->name, "Browser") || !strcmp(a->name, "VLC") ||
			    !strcmp(a->name, "mpv") || !strcmp(a->name, "Audacious") || !strcmp(a->name, "Claude") ||
			    !strcmp(a->name, "Geany")))
				g_ptr_array_add(list, a);
		}
		add_rows(content, list);
	} else if (!strcmp(page, "installed")) {
		gtk_box_pack_start(GTK_BOX(content), heading("Installed"), FALSE, FALSE, 0);
		for (guint i = 0; i < apps->len; i++)
			if (installed(((App *)apps->pdata[i])->package))
				g_ptr_array_add(list, apps->pdata[i]);
		add_rows(content, list);
	} else if (!strcmp(page, "search")) {
		g_autofree char *q = g_utf8_strdown(gtk_entry_get_text(GTK_ENTRY(search)), -1);
		g_auto(GStrv) words = g_strsplit_set(g_strstrip(q), " \t", -1);
		g_autofree char *title = g_strdup_printf("Results for “%s”", gtk_entry_get_text(GTK_ENTRY(search)));
		gtk_box_pack_start(GTK_BOX(content), heading(title), FALSE, FALSE, 0);
		for (guint i = 0; i < apps->len; i++)
			if (matches(apps->pdata[i], words))
				g_ptr_array_add(list, apps->pdata[i]);
		if (list->len)
			add_rows(content, list);
		/* Then everything else in the repository: libraries and tools by their package names. */
		g_autoptr(GPtrArray) more = g_ptr_array_new();
		for (guint i = 0; everything && i < everything->len && more->len < 60; i++) {
			App *a = everything->pdata[i];
			gboolean shelved = FALSE;
			for (guint j = 0; j < apps->len && !shelved; j++)
				shelved = !strcmp(((App *)apps->pdata[j])->package, a->package);
			if (!shelved && matches(a, words))
				g_ptr_array_add(more, a);
		}
		if (more->len) {
			gtk_box_pack_start(GTK_BOX(content), heading("More in G4 Linux's repository"), FALSE, FALSE, 0);
			add_rows(content, more);
		}
		if (!list->len && !more->len)
			gtk_box_pack_start(GTK_BOX(content), label("<span alpha='60%%'>%s</span>",
				everything ? "Nothing found." : "Looking through G4 Linux's repository…", NULL), FALSE, FALSE, 12);
	} else {
		gtk_box_pack_start(GTK_BOX(content), heading(page), FALSE, FALSE, 0);
		for (guint i = 0; i < apps->len; i++) {
			App *a = apps->pdata[i];
			if (a->category && !strcmp(a->category, page))
				g_ptr_array_add(list, a);
		}
		add_rows(content, list);
	}
	gtk_widget_show_all(content);
	gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller)), at);
}

/* ---- The window ---- */

static void go(const char *where)
{
	if (page && !strcmp(page, where))
		return;
	g_free(page);
	page = g_strdup(where);
	gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller)), 0);
	show_page();
}

static void on_side(GtkListBox *lb, GtkListBoxRow *r, gpointer u)
{
	(void)lb; (void)u;
	if (r) {
		gtk_entry_set_text(GTK_ENTRY(search), "");
		go(g_object_get_data(G_OBJECT(r), "page"));
	}
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)u;
	const char *q = gtk_entry_get_text(GTK_ENTRY(e));
	if (!*q) {
		GtkListBoxRow *r = gtk_list_box_get_selected_row(GTK_LIST_BOX(sidebar));
		g_free(page);
		page = g_strdup(r ? g_object_get_data(G_OBJECT(r), "page") : "featured");
		show_page();
		return;
	}
	fetch_everything();
	g_free(page);
	page = g_strdup("search");
	show_page();
}

static void side(const char *title, const char *where)
{
	GtkWidget *l = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_widget_set_margin_start(l, 10);
	gtk_widget_set_margin_top(l, 5);
	gtk_widget_set_margin_bottom(l, 5);
	GtkWidget *r = gtk_list_box_row_new();
	gtk_container_add(GTK_CONTAINER(r), l);
	g_object_set_data_full(G_OBJECT(r), "page", g_strdup(where), g_free);
	gtk_list_box_insert(GTK_LIST_BOX(sidebar), r, -1);
}

static const char *CSS =
	".store-side { background: alpha(@theme_fg_color, 0.04); border-right: 1px solid alpha(@theme_fg_color, 0.12); }"
	".store-row { padding: 9px 6px; }"
	".store-list { background: transparent; }"
	".store-list row { border-bottom: 1px solid alpha(@theme_fg_color, 0.08); }"
	".store-get { border-radius: 13px; padding: 2px 16px; font-weight: 600; }"
	".store-remove { border-radius: 13px; padding: 2px 12px; }"
	".store-banner { color: white; }"
	".store-banner label { color: white; text-shadow: 0 1px 2px alpha(black, 0.35); }"
	".store-banner-get { border-radius: 13px; padding: 2px 16px; font-weight: 600;"
	"  background-image: none; background-color: rgba(255,255,255,0.92); border-color: transparent; box-shadow: none; }"
	".store-banner .store-banner-get label { color: #1d1d1f; text-shadow: none; }"
	".store-banner-get:hover { background-color: white; }"
	".store-status { font-size: smaller; color: #2a62c9; }"
	".store-activity { padding: 10px 18px 12px; border-top: 1px solid alpha(@theme_fg_color, 0.12);"
	"  background: alpha(@theme_fg_color, 0.03); }"
	".store-activity .dim-label { font-size: smaller; }";

static void activate(GtkApplication *app, gpointer u)
{
	const char *query = u;
	if (win) {
		gtk_window_present(GTK_WINDOW(win));
		return;
	}
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	load_store();
	win = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(win), "App Store");
	gtk_window_set_role(GTK_WINDOW(win), "g4-store");
	gtk_window_set_icon_name(GTK_WINDOW(win), "system-software-install");
	GdkMonitor *mon = gdk_display_get_monitor(gdk_display_get_default(), 0);
	GdkRectangle geo = {0, 0, 1024, 768};
	if (mon)
		gdk_monitor_get_workarea(mon, &geo);
	gtk_window_set_default_size(GTK_WINDOW(win), MIN(860, geo.width - 40), MIN(600, geo.height - 110));
	gtk_window_set_position(GTK_WINDOW(win), GTK_WIN_POS_CENTER);

	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_container_add(GTK_CONTAINER(win), outer);
	GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(left), "store-side");
	gtk_widget_set_size_request(left, 190, -1);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_widget_set_margin_start(search, 10);
	gtk_widget_set_margin_end(search, 10);
	gtk_widget_set_margin_top(search, 12);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_start(GTK_BOX(left), search, FALSE, FALSE, 0);
	sidebar = gtk_list_box_new();
	gtk_widget_set_name(sidebar, "store-sidebar");
	gtk_style_context_add_class(gtk_widget_get_style_context(sidebar), "store-list");
	side("Featured", "featured");
	for (char **c = categories; c && *c; c++)
		side(*c, *c);
	side("Installed", "installed");
	g_signal_connect(sidebar, "row-selected", G_CALLBACK(on_side), NULL);
	gtk_box_pack_start(GTK_BOX(left), sidebar, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(outer), left, FALSE, FALSE, 0);

	scroller = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
	gtk_container_set_border_width(GTK_CONTAINER(content), 18);
	gtk_container_add(GTK_CONTAINER(scroller), content);
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(right), scroller, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(right), activity_bar(), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), right, TRUE, TRUE, 0);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete), NULL);

	page = g_strdup("featured");
	gtk_list_box_select_row(GTK_LIST_BOX(sidebar), gtk_list_box_get_row_at_index(GTK_LIST_BOX(sidebar), 0));
	gtk_widget_show_all(win);
	show_page();
	if (query && *query)
		gtk_entry_set_text(GTK_ENTRY(search), query);
	if (!g_getenv("G4_STORE_OFFLINE"))
		fetch_store();
}

int main(int argc, char **argv)
{
	const char *query = NULL;
	if (argc > 2 && !strcmp(argv[1], "--search"))
		query = argv[2], argc = 1;
	GtkApplication *app = gtk_application_new("org.g4linux.Store", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), (gpointer)query);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
