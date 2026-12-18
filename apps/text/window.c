/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Text's windows: one per document, each with its menus, the find bar and a small
 * status line (where the cursor is, and how the file is written). A rich text document
 * (rich.c) has the format bar and the ruler along its top instead of the status line, as
 * TextEdit's has; Format > Make Plain Text (Shift-Command-T) and back. */
#include "text.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"
#include "g4glass.h"
#include "g4print.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Big files are shown plainly (no colours, wrapping or line numbers: each costs every
 * line some work, which a G4 feels at tens of thousands of lines). Files past
 * READ_AHEAD are read in the background, and put in the window a piece at a time, so
 * the window is up at once and stays responsive. */
#define BIG_FILE (1024 * 1024)
#define BIG_LINES 20000
#define READ_AHEAD (256 * 1024)
#define PIECE (192 * 1024)
#define LONG_LINE 20000         /* past this, the column counts characters, not tab stops */

typedef struct Load Load;

typedef struct {
	GtkWindow *win;
	GtkSourceView *view;
	GtkSourceBuffer *buf;
	GtkSourceSearchContext *search;
	GtkWidget *find, *find_entry, *find_count, *replace_row, *replace_entry, *replace_check, *case_check;
	GtkWidget *info, *info_label;           /* "changed by another program" */
	GtkWidget *status_left, *status_right;
	char *path;                             /* NULL: not saved yet */
	char *name;                             /* "Untitled 2", or the file's name */
	Format fmt;
	gboolean exists;                        /* the file is on disk */
	gboolean readonly, big, asking;
	gboolean loading, dying;
	gboolean replaced;                      /* the find bar says how many were replaced */
	gint64 mtime;                           /* the file's, when read or last saved */
	guint lang_id, feed_id;
	char *feed;                             /* a big file's text, going into the window */
	gsize feed_len, feed_at;
	int feed_line;                          /* where the cursor goes once it's in */
	Load *pending;                          /* a big file being read */
	gint64 load_started;
	int last_line, last_col;
	Rich *rich;                             /* rich text: its formatting, format bar and ruler; NULL plain */
	GtkWidget *top;                         /* where the format bar and ruler go */
	GtkWidget *status;
	gboolean ruler;                         /* the ruler is shown (Format > Text > Show Ruler) */
} Doc;

static GtkSourceStyleScheme *scheme;
static GtkCssProvider *font_css;
static char *last_dir;

static void doc_title(Doc *d);
static void doc_status(Doc *d);
static void doc_apply(Doc *d);
static gboolean doc_save(Doc *d);
static void cmd_open(Doc *d);
static void rich_on(Doc *d);
static void rich_off(Doc *d);
static void kind_menu(Doc *d);

/* ---- Finding documents ---- */

static Doc *doc_of(gpointer win)
{
	return win ? g_object_get_data(G_OBJECT(win), "text-doc") : NULL;
}

/* Every document, the one used last first. */
static GList *all_docs(void)
{
	GList *out = NULL;
	for (GList *l = gtk_application_get_windows(text_app); l; l = l->next)
		if (doc_of(l->data))
			out = g_list_append(out, doc_of(l->data));
	return out;
}

static Doc *front_doc(void)
{
	GList *docs = all_docs();
	Doc *d = docs ? docs->data : NULL;
	g_list_free(docs);
	return d;
}

static GtkTextBuffer *tb(Doc *d) { return GTK_TEXT_BUFFER(d->buf); }
static gboolean edited(Doc *d) { return gtk_text_buffer_get_modified(tb(d)); }

/* A new window with nothing typed in it, which a file opened next can take over. */
static gboolean untouched(Doc *d)
{
	return d && !d->path && !edited(d) && gtk_text_buffer_get_char_count(tb(d)) == 0 &&
	       !gtk_source_buffer_can_undo(d->buf);
}

static char *untitled_name(void)
{
	for (int n = 1;; n++) {
		char *s = n == 1 ? g_strdup("Untitled") : g_strdup_printf("Untitled %d", n);
		gboolean used = FALSE;
		GList *docs = all_docs();
		for (GList *l = docs; l && !used; l = l->next)
			used = !((Doc *)l->data)->path && !g_strcmp0(((Doc *)l->data)->name, s);
		g_list_free(docs);
		if (!used)
			return s;
		g_free(s);
	}
}

static gint64 file_mtime(const char *path)
{
	struct stat st;
	if (!path || stat(path, &st) != 0)
		return 0;
	return (gint64)st.st_mtim.tv_sec * 1000000 + st.st_mtim.tv_nsec / 1000;
}

/* ---- Messages ---- */

static void tell(GtkWindow *parent, const char *what, const char *why)
{
	GtkWidget *m = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", what);
	if (why)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", why);
	gtk_window_set_title(GTK_WINDOW(m), "Text");
	gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
}

/* A question with buttons (label, response, ...; NULL): the response, or CANCEL. */
static int ask(GtkWindow *parent, const char *what, const char *why, ...)
{
	GtkWidget *m = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "%s", what);
	if (why)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", why);
	gtk_window_set_title(GTK_WINDOW(m), "Text");
	va_list ap;
	va_start(ap, why);
	const char *label;
	int last = GTK_RESPONSE_CANCEL;
	while ((label = va_arg(ap, const char *))) {
		last = va_arg(ap, int);
		gtk_dialog_add_button(GTK_DIALOG(m), label, last);
	}
	va_end(ap);
	gtk_dialog_set_default_response(GTK_DIALOG(m), last);
	int r = gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
	return r == GTK_RESPONSE_DELETE_EVENT ? GTK_RESPONSE_CANCEL : r;
}

/* ---- Recent documents ---- */

static void add_recent(const char *path)
{
	g_autofree char *uri = g_filename_to_uri(path, NULL, NULL);
	if (!uri)
		return;
	GtkRecentData rd = {
		.mime_type = (char *)"text/plain",
		.app_name = (char *)"g4-text",
		.app_exec = (char *)"g4-text %f",
	};
	gtk_recent_manager_add_full(gtk_recent_manager_get_default(), uri, &rd);
}

static void set_state(Doc *d, const char *name, GVariant *v, gboolean enabled);

static gint newest_first(gconstpointer a, gconstpointer b)
{
	time_t ta = gtk_recent_info_get_modified((GtkRecentInfo *)a);
	time_t tb_ = gtk_recent_info_get_modified((GtkRecentInfo *)b);
	return ta < tb_ ? 1 : ta > tb_ ? -1 : 0;
}

static void act_open_recent(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	g_autoptr(GFile) f = g_file_new_for_path(g_variant_get_string(v, NULL));
	text_open(f);
}

static void on_clear_recent(void)
{
	GtkRecentManager *rm = gtk_recent_manager_get_default();
	GList *items = gtk_recent_manager_get_items(rm);
	for (GList *l = items; l; l = l->next)
		if (gtk_recent_info_has_application(l->data, "g4-text"))
			gtk_recent_manager_remove_item(rm, gtk_recent_info_get_uri(l->data), NULL);
	g_list_free_full(items, (GDestroyNotify)gtk_recent_info_unref);
}

/* File > Open Recent: Text's own files, newest first, filled after the first window shows (not at start)
 * and again whenever the list changes. */
static void fill_recent(void)
{
	GMenu *menu = g4_menu_part(text_app, "recent");
	if (!menu)
		return;
	g_menu_remove_all(menu);
	GMenu *files = g_menu_new(), *clear = g_menu_new();
	GList *items = g_list_sort(gtk_recent_manager_get_items(gtk_recent_manager_get_default()), newest_first);
	int n = 0;
	for (GList *l = items; l && n < 12; l = l->next) {
		GtkRecentInfo *ri = l->data;
		if (!gtk_recent_info_has_application(ri, "g4-text"))
			continue;
		g_autofree char *path = g_filename_from_uri(gtk_recent_info_get_uri(ri), NULL, NULL);
		if (!path || !g_file_test(path, G_FILE_TEST_IS_REGULAR))
			continue;
		g_autofree char *name = g_filename_display_basename(path);
		GMenuItem *i = g_menu_item_new(name, NULL);
		g_menu_item_set_action_and_target_value(i, "app.open-recent", g_variant_new_string(path));
		g_menu_append_item(files, i);
		g_object_unref(i);
		n++;
	}
	g_list_free_full(items, (GDestroyNotify)gtk_recent_info_unref);
	g_menu_append(clear, "Clear Menu", "app.clear-recent");
	g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(text_app), "clear-recent")), n > 0);
	g_menu_append_section(menu, NULL, G_MENU_MODEL(files));
	g_menu_append_section(menu, NULL, G_MENU_MODEL(clear));
	g_object_unref(files);
	g_object_unref(clear);
}

static gboolean fill_recent_later(gpointer data)
{
	(void)data;
	fill_recent();
	g_signal_connect(gtk_recent_manager_get_default(), "changed", G_CALLBACK(fill_recent), NULL);
	return G_SOURCE_REMOVE;
}

/* ---- Looks ---- */

/* The desktop's own font family, for "" (Inter, or what the user chose). */
static char *desktop_family(void)
{
	g_autofree char *name = NULL;
	g_object_get(gtk_settings_get_default(), "gtk-font-name", &name, NULL);
	PangoFontDescription *fd = pango_font_description_from_string(name ? name : "Sans");
	const char *fam = pango_font_description_get_family(fd);
	char *out = g_strdup(fam && *fam ? fam : "Sans");
	pango_font_description_free(fd);
	return out;
}

static char *current_family(void)
{
	if (settings.mono)
		return g_strdup(settings.mono_font);
	return *settings.font ? g_strdup(settings.font) : desktop_family();
}

static char *css_quoted(const char *s)
{
	GString *q = g_string_new(NULL);
	for (const char *p = s; *p; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_c(q, '\\');
		g_string_append_c(q, *p);
	}
	return g_string_free(q, FALSE);
}

/* Plain documents in the font chosen (Format > Font…, View > Bigger); rich ones in the
 * desktop's at 12 points, under their own formatting, as TextEdit's are. */
static void font_css_update(void)
{
	g_autofree char *fam = current_family();
	g_autofree char *desk = desktop_family();
	g_autofree char *q = css_quoted(fam);
	g_autofree char *qd = css_quoted(desk);
	g_autofree char *css = g_strdup_printf(
		"textview.g4text-view { font-family: \"%s\", %s; font-size: %dpt; }\n"
		"textview.g4text-view.g4text-rich { font-family: \"%s\", sans-serif; font-size: 12pt; }\n",
		q, settings.mono ? "monospace" : "sans-serif", settings.font_size, qd);
	gtk_css_provider_load_from_data(font_css, css, -1, NULL);
}

/* What kind of file it is, for its colours. A few of G4 Linux's own (Portage's
 * settings, the desktop's .conf files) are named here; the rest are guessed. */
static GtkSourceLanguage *guess_language(Doc *d)
{
	GtkSourceLanguageManager *lm = gtk_source_language_manager_get_default();
	g_autofree char *base = g_path_get_basename(d->path);
	const char *dot = strrchr(base, '.');
	const char *id = NULL;
	if (!strcmp(base, "make.conf") || strstr(d->path, "/etc/portage/") || g_str_has_suffix(base, ".bashrc") ||
	    !strcmp(base, ".profile") || !strcmp(base, "bashrc"))
		id = "sh";
	else if (dot && (!strcmp(dot, ".conf") || !strcmp(dot, ".cfg") || !strcmp(dot, ".list") ||
			 !strcmp(dot, ".ini") || !strcmp(dot, ".service") || !strcmp(dot, ".rules")))
		id = "ini";
	else if (dot && (!strcmp(dot, ".ebuild") || !strcmp(dot, ".eclass")))
		id = "gentoo";
	if (id)
		return gtk_source_language_manager_get_language(lm, id);

	GtkTextIter s, e;
	gtk_text_buffer_get_start_iter(tb(d), &s);
	e = s;
	gtk_text_iter_forward_chars(&e, 2048);
	g_autofree char *head = gtk_text_buffer_get_text(tb(d), &s, &e, TRUE);
	gboolean uncertain = FALSE;
	g_autofree char *ct = g_content_type_guess(base, (const guchar *)head, strlen(head), &uncertain);
	if (ct && g_content_type_equals(ct, "text/plain"))
		g_clear_pointer(&ct, g_free);
	return gtk_source_language_manager_guess_language(lm, base, ct);
}

static gboolean set_language(gpointer data)
{
	Doc *d = data;
	d->lang_id = 0;
	GtkSourceLanguage *l = NULL;
	if (settings.colours && d->path && !d->big && !d->rich)
		l = guess_language(d);
	gtk_source_buffer_set_language(d->buf, l);
	gtk_source_buffer_set_highlight_matching_brackets(d->buf, l != NULL);
	doc_status(d);
	return G_SOURCE_REMOVE;
}

/* After the window is up: reading the languages' list takes a moment on a G4. */
static void language_later(Doc *d)
{
	if (!d->lang_id)
		d->lang_id = g_idle_add(set_language, d);
}

static void doc_apply(Doc *d)
{
	/* A big file shows plainly, whatever the settings: its menu items say so. A rich one
	 * wraps to the window, without line numbers, colours or the plain text's settings. */
	gboolean rich = d->rich != NULL;
	gboolean wrap = (settings.wrap || rich) && !d->big, numbers = settings.line_numbers && !d->big && !rich;
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(d->view), wrap ? (rich ? GTK_WRAP_WORD : GTK_WRAP_WORD_CHAR) : GTK_WRAP_NONE);
	gtk_source_view_set_show_line_numbers(d->view, numbers);
	if (!rich)
		gtk_source_view_set_tab_width(d->view, (guint)settings.tab_width);
	set_state(d, "mono", g_variant_new_boolean(settings.mono), !rich);
	set_state(d, "wrap", g_variant_new_boolean(wrap), !d->big && !rich);
	set_state(d, "numbers", g_variant_new_boolean(numbers), !d->big && !rich);
	set_state(d, "colours", g_variant_new_boolean(settings.colours && !d->big && !rich), !d->big && !rich);
	char tab[4];
	g_snprintf(tab, sizeof tab, "%d", settings.tab_width);
	set_state(d, "tab", g_variant_new_string(tab), !rich);
	set_state(d, "eol", g_variant_new_int32(d->fmt.eol), !rich);
	set_state(d, "enc", g_variant_new_int32(d->fmt.enc == ENC_UTF16BE ? ENC_UTF16LE : d->fmt.enc), !rich);
	set_state(d, "reopen", NULL, !rich);
	static const char *const rich_only[] = {"bold", "italic", "underline", "strikethrough", "font-bigger",
						"font-smaller", "align"};
	for (guint i = 0; i < G_N_ELEMENTS(rich_only); i++)
		set_state(d, rich_only[i], NULL, rich);
	set_state(d, "ruler", g_variant_new_boolean(rich && d->ruler), rich);
	set_state(d, "rich-text", NULL, !d->big && !d->loading);
	if (d->status)
		gtk_widget_set_visible(d->status, !rich);
}

/* The settings changed (in any window): every window follows. */
static void settings_changed(void)
{
	settings_save();
	font_css_update();
	GList *docs = all_docs();
	for (GList *l = docs; l; l = l->next) {
		Doc *d = l->data;
		doc_apply(d);
		gboolean want = settings.colours && d->path && !d->big && !d->rich;
		if (want != (gtk_source_buffer_get_language(d->buf) != NULL))
			language_later(d);
	}
	g_list_free(docs);
}

/* ---- The title and the status line ---- */

static void doc_title(Doc *d)
{
	gboolean e = edited(d) && !d->loading;
	/* The dot: changes not yet saved, as the Mac's Window menu shows them. */
	g_autofree char *t = g_strdup_printf("%s%s", e ? "• " : "", d->name);
	gtk_window_set_title(d->win, t);
	set_state(d, "revert", NULL, d->exists && e);
}

static void doc_status(Doc *d)
{
	if (d->loading) {
		char s[64];
		int pc = d->feed_len ? (int)(d->feed_at * 100 / d->feed_len) : 0;
		if (d->feed_len)
			g_snprintf(s, sizeof s, "Opening…  %d%%", pc);
		else
			g_snprintf(s, sizeof s, "Opening…");
		gtk_label_set_text(GTK_LABEL(d->status_left), s);
		return;
	}
	GString *s = g_string_new(NULL);
	GtkSourceLanguage *l = gtk_source_buffer_get_language(d->buf);
	if (l)
		g_string_append_printf(s, "%s  ·  ", gtk_source_language_get_name(l));
	g_string_append_printf(s, "%s  ·  %s", enc_short(d->fmt.enc), eol_short(d->fmt.eol));
	if (d->readonly)
		g_string_append(s, "  ·  Read Only");
	gtk_label_set_text(GTK_LABEL(d->status_left), s->str);
	g_string_free(s, TRUE);
}

static void doc_position(Doc *d)
{
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_mark(tb(d), &it, gtk_text_buffer_get_insert(tb(d)));
	int line = gtk_text_iter_get_line(&it) + 1;
	int off = gtk_text_iter_get_line_offset(&it);
	int col = (off > LONG_LINE ? off : (int)gtk_source_view_get_visual_column(d->view, &it)) + 1;
	if (line == d->last_line && col == d->last_col)
		return;
	d->last_line = line;
	d->last_col = col;
	char s[64];
	g_snprintf(s, sizeof s, "Line %d, Column %d", line, col);
	gtk_label_set_text(GTK_LABEL(d->status_right), s);
}

static void on_mark_set(GtkTextBuffer *b, GtkTextIter *it, GtkTextMark *m, Doc *d)
{
	(void)it;
	if (m == gtk_text_buffer_get_insert(b))
		doc_position(d);
}

static void on_changed(GtkTextBuffer *b, Doc *d) { (void)b; doc_position(d); }
static void on_modified(GtkTextBuffer *b, Doc *d) { (void)b; doc_title(d); }

static void on_can_undo(GObject *o, GParamSpec *p, Doc *d)
{
	(void)o; (void)p;
	set_state(d, "undo", NULL, gtk_source_buffer_can_undo(d->buf));
	set_state(d, "redo", NULL, gtk_source_buffer_can_redo(d->buf));
}

/* ---- Reading and saving ---- */

static void set_path(Doc *d, const char *path)
{
	g_free(d->path);
	g_free(d->name);
	d->path = g_strdup(path);
	d->name = g_filename_display_basename(path);
	g_free(last_dir);
	last_dir = g_path_get_dirname(path);
}

static void set_text(Doc *d, const char *text, gsize len)
{
	gtk_source_buffer_begin_not_undoable_action(d->buf);
	gtk_text_buffer_set_text(tb(d), text, (gint)len);
	gtk_source_buffer_end_not_undoable_action(d->buf);
	GtkTextIter start;
	gtk_text_buffer_get_start_iter(tb(d), &start);
	gtk_text_buffer_place_cursor(tb(d), &start);
	gtk_text_buffer_set_modified(tb(d), FALSE);
}

static gboolean is_big(const char *text, gsize len)
{
	if (len > BIG_FILE)
		return TRUE;
	gsize lines = 0;
	for (const char *p = text, *end = text + len; (p = memchr(p, '\n', (size_t)(end - p))); p++)
		if (++lines > BIG_LINES)
			return TRUE;
	return FALSE;
}

/* Is the file rich text (RTF)? By its first bytes. */
static gboolean file_is_rtf(const char *path)
{
	char head[8] = {0};
	FILE *f = fopen(path, "rb");
	size_t n = f ? fread(head, 1, 5, f) : 0;
	if (f)
		fclose(f);
	return rich_is_rtf(path, head, n);
}

static gboolean doc_read_rich(Doc *d, const char *path, GtkWindow *parent)
{
	g_autoptr(GError) err = NULL;
	g_autofree char *data = NULL;
	gsize len = 0;
	if (!g_file_get_contents(path, &data, &len, &err)) {
		g_autofree char *name = g_filename_display_basename(path);
		g_autofree char *what = g_strdup_printf("The document “%s” couldn't be opened.", name);
		tell(parent, what, err->message);
		return FALSE;
	}
	rich_on(d);
	gtk_source_buffer_begin_not_undoable_action(d->buf);
	gboolean ok = len == 0 || rich_load(d->rich, data, len, &err);
	if (len == 0)
		gtk_text_buffer_set_text(tb(d), "", 0);
	gtk_source_buffer_end_not_undoable_action(d->buf);
	if (!ok) {
		g_autofree char *name = g_filename_display_basename(path);
		g_autofree char *what = g_strdup_printf("The document “%s” couldn't be opened.", name);
		tell(parent, what, err->message);
		return FALSE;
	}
	gtk_text_buffer_set_modified(tb(d), FALSE);
	d->fmt.enc = ENC_UTF8;
	d->fmt.bom = FALSE;
	d->fmt.eol = EOL_LF;
	d->big = FALSE;
	set_path(d, path);
	d->exists = TRUE;
	d->mtime = file_mtime(path);
	d->readonly = access(path, W_OK) != 0;
	return TRUE;
}

/* Read the file into the document; FALSE (and a message) if it can't be. */
static gboolean doc_read(Doc *d, const char *path, Enc force, GtkWindow *parent)
{
	if (force == ENC_AUTO && file_is_rtf(path))
		return doc_read_rich(d, path, parent);
	g_autoptr(GError) err = NULL;
	gsize len = 0;
	Format fmt;
	gint64 t0 = g_get_monotonic_time();
	g_autofree char *text = file_load(path, force, &len, &fmt, &err);
	if (!text) {
		g_autofree char *name = g_filename_display_basename(path);
		g_autofree char *what = g_strdup_printf("The document “%s” couldn't be opened.", name);
		tell(parent, what, err->message);
		return FALSE;
	}
	gint64 t1 = g_get_monotonic_time();
	rich_off(d);
	d->fmt = fmt;
	d->big = is_big(text, len);
	set_text(d, text, len);
	set_path(d, path);
	d->exists = TRUE;
	d->mtime = file_mtime(path);
	d->readonly = access(path, W_OK) != 0;
	if (g_getenv("G4_TEXT_TIMING"))
		g_printerr("g4-text: %s: %lu bytes read in %d ms, shown in %d ms\n", path, (unsigned long)len,
			   (int)((t1 - t0) / 1000), (int)((g_get_monotonic_time() - t1) / 1000));
	return TRUE;
}

/* ---- Big files: read in the background, then put in a piece at a time ---- */

struct Load {
	Doc *d;                 /* NULL once the window has closed */
	char *path;
	Enc force;
	char *text;
	gsize len;
	Format fmt;
	gboolean big, fresh, was_untitled;
	gint64 started;
};

static void load_free(gpointer data)
{
	Load *l = data;
	if (l->d)
		l->d->pending = NULL;
	g_free(l->path);
	g_free(l->text);
	g_free(l);
}

static void load_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
	(void)src; (void)c;
	Load *l = data;
	GError *err = NULL;
	l->text = file_load(l->path, l->force, &l->len, &l->fmt, &err);
	if (!l->text) {
		g_task_return_error(task, err);
		return;
	}
	l->big = is_big(l->text, l->len);
	g_task_return_boolean(task, TRUE);
}

static void loading(Doc *d, gboolean on)
{
	d->loading = on;
	gtk_text_view_set_editable(GTK_TEXT_VIEW(d->view), !on);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(d->view), !on);
	GdkWindow *w = gtk_widget_get_window(GTK_WIDGET(d->win));
	if (w) {
		GdkCursor *c = on ? gdk_cursor_new_from_name(gdk_window_get_display(w), "progress") : NULL;
		gdk_window_set_cursor(w, c);
		if (c)
			g_object_unref(c);
	}
}

static void feed_done(Doc *d)
{
	d->feed_id = 0;
	g_clear_pointer(&d->feed, g_free);
	gtk_source_buffer_end_not_undoable_action(d->buf);
	loading(d, FALSE);
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_line(tb(d), &it, MAX(d->feed_line, 0));
	gtk_text_buffer_place_cursor(tb(d), &it);
	if (d->feed_line > 0)
		gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view), gtk_text_buffer_get_insert(tb(d)), 0.2, FALSE, 0, 0);
	gtk_text_buffer_set_modified(tb(d), FALSE);
	d->last_line = -1;
	doc_position(d);
	doc_title(d);
	doc_status(d);
	language_later(d);
	if (g_getenv("G4_TEXT_TIMING"))
		g_printerr("g4-text: %s: %lu bytes in the window %d ms after opening began\n", d->path,
			   (unsigned long)d->feed_len, (int)((g_get_monotonic_time() - d->load_started) / 1000));
}

/* One piece, ending after a line (so no character is split), between the window's
 * redraws: it keeps up with the mouse and keys while a big file goes in. */
static gboolean feed_step(gpointer data)
{
	Doc *d = data;
	gsize left = d->feed_len - d->feed_at, n = MIN(left, PIECE);
	if (n < left) {
		const char *nl = memchr(d->feed + d->feed_at + n, '\n', left - n);
		n = nl ? (gsize)(nl - (d->feed + d->feed_at)) + 1 : left;
	}
	GtkTextIter end;
	gtk_text_buffer_get_end_iter(tb(d), &end);
	gtk_text_buffer_insert(tb(d), &end, d->feed + d->feed_at, (gint)n);
	if (d->feed_at == 0) {
		GtkTextIter start;
		gtk_text_buffer_get_start_iter(tb(d), &start);
		gtk_text_buffer_place_cursor(tb(d), &start);
	}
	d->feed_at += n;
	if (d->feed_at < d->feed_len) {
		doc_status(d);
		return G_SOURCE_CONTINUE;
	}
	feed_done(d);
	return G_SOURCE_REMOVE;
}

static void load_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)src; (void)data;
	Load *l = g_task_get_task_data(G_TASK(res));
	g_autoptr(GError) err = NULL;
	gboolean ok = g_task_propagate_boolean(G_TASK(res), &err);
	Doc *d = l->d;
	if (!d)
		return;         /* its window closed while it was read */
	d->pending = NULL;
	l->d = NULL;
	if (!ok) {
		loading(d, FALSE);
		g_autofree char *name = g_filename_display_basename(l->path);
		g_autofree char *what = g_strdup_printf("The document “%s” couldn't be opened.", name);
		tell(d->win, what, err->message);
		if (l->fresh) {
			gtk_widget_destroy(GTK_WIDGET(d->win));
			return;
		}
		if (l->was_untitled) {
			g_clear_pointer(&d->path, g_free);
			g_free(d->name);
			d->name = untitled_name();
			d->exists = FALSE;
		}
		doc_title(d);
		doc_status(d);
		return;
	}
	d->fmt = l->fmt;
	d->big = l->big;
	doc_apply(d);
	gtk_source_buffer_set_language(d->buf, NULL);
	gtk_source_buffer_begin_not_undoable_action(d->buf);
	gtk_text_buffer_set_text(tb(d), "", 0);
	d->feed = g_steal_pointer(&l->text);
	d->feed_len = l->len;
	d->feed_at = 0;
	d->load_started = l->started;
	d->feed_id = g_idle_add_full(GDK_PRIORITY_REDRAW + 2, feed_step, d, NULL);
	doc_status(d);
}

/* Read a file into the document: now, or a big one in the background while the window
 * shows "Opening…". The cursor goes to LINE (from 0). FALSE if it couldn't be read
 * (and the reason was shown). */
static gboolean doc_open(Doc *d, const char *path, Enc force, int line, gboolean fresh, GtkWindow *parent)
{
	if (d->loading)
		return TRUE;
	struct stat st;
	if (stat(path, &st) != 0 || st.st_size < READ_AHEAD || file_is_rtf(path)) {
		if (!doc_read(d, path, force, parent))
			return FALSE;
		if (line > 0) {
			GtkTextIter it;
			gtk_text_buffer_get_iter_at_line(tb(d), &it, line);
			gtk_text_buffer_place_cursor(tb(d), &it);
			gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view), gtk_text_buffer_get_insert(tb(d)), 0.2, FALSE, 0, 0);
		}
		doc_apply(d);
		doc_title(d);
		doc_status(d);
		language_later(d);
		return TRUE;
	}
	Load *l = g_new0(Load, 1);
	l->d = d;
	l->path = g_strdup(path);
	l->force = force;
	l->fresh = fresh;
	l->was_untitled = d->path == NULL;
	l->started = g_get_monotonic_time();
	d->pending = l;
	set_path(d, path);
	d->exists = TRUE;
	d->mtime = file_mtime(path);
	d->readonly = access(path, W_OK) != 0;
	d->feed_line = line;
	d->feed_len = d->feed_at = 0;
	loading(d, TRUE);
	doc_title(d);
	doc_status(d);
	GTask *t = g_task_new(NULL, NULL, load_done, NULL);
	g_task_set_task_data(t, l, load_free);
	g_task_run_in_thread(t, load_thread);
	g_object_unref(t);
	return TRUE;
}

static gboolean doc_write(Doc *d, const char *path)
{
	GtkTextIter s, e;
	gtk_text_buffer_get_bounds(tb(d), &s, &e);
	g_autofree char *text = d->rich ? NULL : gtk_text_buffer_get_text(tb(d), &s, &e, TRUE);
	if (d->rich) {
		gsize len = 0;
		g_autofree char *rtf = rich_save(d->rich, &len);
		g_autoptr(GError) err = NULL;
		if (!g_file_set_contents(path, rtf, (gssize)len, &err)) {
			g_autofree char *name = g_filename_display_basename(path);
			g_autofree char *what = g_strdup_printf("The document “%s” couldn't be saved.", name);
			tell(d->win, what, err->message);
			return FALSE;
		}
	}
	while (!d->rich) {
		g_autoptr(GError) err = NULL;
		if (file_save(path, text, strlen(text), &d->fmt, &err))
			break;
		g_autofree char *name = g_filename_display_basename(path);
		if (g_error_matches(err, G_CONVERT_ERROR, G_CONVERT_ERROR_ILLEGAL_SEQUENCE)) {
			g_autofree char *what = g_strdup_printf("“%s” has characters %s can't hold.", name,
								enc_name(d->fmt.enc));
			g_autofree char *why = g_strdup_printf("%s Save it as Unicode (UTF-8) instead? "
							       "Newer programs all read it.", err->message);
			if (ask(d->win, what, why, "Cancel", GTK_RESPONSE_CANCEL, "Save as UTF-8", GTK_RESPONSE_ACCEPT,
				NULL) != GTK_RESPONSE_ACCEPT)
				return FALSE;
			d->fmt.enc = ENC_UTF8;
			d->fmt.bom = FALSE;
			continue;
		}
		g_autofree char *what = g_strdup_printf("The document “%s” couldn't be saved.", name);
		tell(d->win, what, err->message);
		return FALSE;
	}
	gtk_text_buffer_set_modified(tb(d), FALSE);
	d->exists = TRUE;
	d->mtime = file_mtime(path);
	d->readonly = access(path, W_OK) != 0;
	add_recent(path);
	doc_apply(d);
	doc_status(d);
	return TRUE;
}

/* GTK opens its file dialogs at the size last used, which can be more than a 1024x768
 * screen holds (the title bar then sits off the top): bring such a one back on. */
static gboolean fit_screen(GtkWidget *w, GdkEvent *e, gpointer data)
{
	(void)e; (void)data;
	GdkWindow *gw = gtk_widget_get_window(w);
	if (!gw)
		return FALSE;
	GdkRectangle wa;
	gdk_monitor_get_workarea(gdk_display_get_monitor_at_window(gdk_window_get_display(gw), gw), &wa);
	int width, height;
	gtk_window_get_size(GTK_WINDOW(w), &width, &height);
	if (width <= wa.width - 40 && height <= wa.height - 40)
		return FALSE;
	width = MIN(width, wa.width * 85 / 100);
	height = MIN(height, wa.height * 85 / 100);
	gtk_window_resize(GTK_WINDOW(w), width, height);
	gtk_window_move(GTK_WINDOW(w), wa.x + (wa.width - width) / 2, wa.y + (wa.height - height) / 3);
	return FALSE;
}

static char *documents_dir(void)
{
	const char *docs = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
	if (docs && g_file_test(docs, G_FILE_TEST_IS_DIR))
		return g_strdup(docs);
	return g_strdup(g_get_home_dir());
}

static gboolean doc_save_as(Doc *d)
{
	if (d->loading)
		return FALSE;
	GtkWidget *dlg = gtk_file_chooser_dialog_new("Save As", d->win, GTK_FILE_CHOOSER_ACTION_SAVE,
						     "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT, NULL);
	GtkFileChooser *fc = GTK_FILE_CHOOSER(dlg);
	g_signal_connect(dlg, "map-event", G_CALLBACK(fit_screen), NULL);
	gtk_file_chooser_set_do_overwrite_confirmation(fc, TRUE);
	gtk_file_chooser_set_local_only(fc, TRUE);
	gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
	if (d->path && d->exists) {
		gtk_file_chooser_set_filename(fc, d->path);
	} else {
		g_autofree char *dir = d->path ? g_path_get_dirname(d->path) : last_dir ? g_strdup(last_dir) : documents_dir();
		gtk_file_chooser_set_current_folder(fc, dir);
		/* (a document made rich or plain keeps its name, with the new kind's ending) */
		g_autofree char *name = d->path || strchr(d->name, '.') ? g_strdup(d->name)
			: g_strconcat(d->name, d->rich ? ".rtf" : ".txt", NULL);
		gtk_file_chooser_set_current_name(fc, name);
	}
	gboolean ok = FALSE;
	if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *path = gtk_file_chooser_get_filename(fc);
		gtk_widget_hide(dlg);
		if (path && doc_write(d, path)) {
			set_path(d, path);
			d->big = gtk_text_buffer_get_char_count(tb(d)) > BIG_FILE;
			doc_title(d);
			doc_status(d);
			language_later(d);
			ok = TRUE;
		}
	}
	gtk_widget_destroy(dlg);
	return ok;
}

static gboolean doc_save(Doc *d)
{
	if (d->loading)
		return FALSE;
	if (!d->path)
		return doc_save_as(d);
	return doc_write(d, d->path);
}

/* May the window close? Asks about unsaved changes: Save, Don't Save or Cancel. */
static gboolean doc_may_close(Doc *d)
{
	if (d->loading || !edited(d) || (!d->path && gtk_text_buffer_get_char_count(tb(d)) == 0))
		return TRUE;
	if (d->asking)
		return FALSE;
	gtk_window_present(d->win);
	g_autofree char *what = g_strdup_printf("Do you want to save the changes you made in “%s”?", d->name);
	d->asking = TRUE;
	int r = ask(d->win, what, "Your changes will be lost if you don't save them.",
		    "_Don't Save", GTK_RESPONSE_REJECT, "_Cancel", GTK_RESPONSE_CANCEL, "_Save", GTK_RESPONSE_ACCEPT,
		    NULL);
	d->asking = FALSE;
	if (r == GTK_RESPONSE_REJECT)
		return TRUE;
	if (r == GTK_RESPONSE_ACCEPT)
		return doc_save(d);
	return FALSE;
}

static void remember_size(Doc *d)
{
	if (gtk_window_is_maximized(d->win))
		return;
	int w, h;
	gtk_window_get_size(d->win, &w, &h);
	if (w != settings.width || h != settings.height) {
		settings.width = w;
		settings.height = h;
		settings_save();
	}
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, Doc *d)
{
	(void)w; (void)e;
	if (!doc_may_close(d))
		return TRUE;
	remember_size(d);
	return FALSE;
}

/* ---- Changed by another program ---- */

static void reload(Doc *d)
{
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_mark(tb(d), &it, gtk_text_buffer_get_insert(tb(d)));
	g_autofree char *path = g_strdup(d->path);
	doc_open(d, path, ENC_AUTO, gtk_text_iter_get_line(&it), FALSE, d->win);
	gtk_widget_hide(d->info);
}

static void on_info(GtkInfoBar *bar, int response, Doc *d)
{
	(void)bar;
	if (response == 1)
		reload(d);
	else
		d->mtime = file_mtime(d->path);   /* keep this version: don't ask again for this change */
	gtk_widget_hide(d->info);
}

static void on_active(GObject *o, GParamSpec *p, Doc *d)
{
	(void)o; (void)p;
	if (gtk_window_is_active(d->win))
		kind_menu(d);
	if (!gtk_window_is_active(d->win) || !d->path || !d->exists || d->asking || d->loading)
		return;
	gint64 now = file_mtime(d->path);
	if (!now || now == d->mtime)
		return;
	if (!edited(d)) {
		reload(d);
		return;
	}
	g_autofree char *msg = g_strdup_printf("“%s” was changed by another program.", d->name);
	gtk_label_set_text(GTK_LABEL(d->info_label), msg);
	gtk_widget_show(d->info);
}

/* ---- Rich and plain ---- */

/* A window with a toolbar asks g4-wm for a title bar that runs on into it. */
static void frame_style(Doc *d)
{
	GdkWindow *w = gtk_widget_get_window(GTK_WIDGET(d->win));
	if (!w)
		return;
	GdkAtom a = gdk_atom_intern_static_string("_G4_FRAME_STYLE");
	if (d->rich)
		gdk_property_change(w, a, gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE,
				    (const guchar *)"unified", 7);
	else
		gdk_property_delete(w, a);
}

static void on_realize(GtkWidget *w, Doc *d) { (void)w; frame_style(d); }

static void rich_on(Doc *d)
{
	if (d->rich)
		return;
	gtk_source_buffer_set_language(d->buf, NULL);
	gtk_source_buffer_set_highlight_matching_brackets(d->buf, FALSE);
	gtk_source_view_set_auto_indent(d->view, FALSE);
	gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(d->view)), "g4text-rich");
	gint64 t0 = g_get_monotonic_time();
	d->rich = rich_new(GTK_TEXT_VIEW(d->view), NULL, NULL);
	if (g_getenv("G4_TEXT_TIMING"))
		g_printerr("g4-text: the format bar and ruler made in %d ms\n", (int)((g_get_monotonic_time() - t0) / 1000));
	gtk_box_pack_start(GTK_BOX(d->top), rich_bar(d->rich), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(d->top), rich_ruler(d->rich), FALSE, FALSE, 0);
	/* A new window opens wide enough for the whole format bar; it may still be made narrower (the bar
	 * then cut off at its end, rich_bar), as when g4-wm tiles two windows side by side. */
	if (!gtk_widget_get_mapped(GTK_WIDGET(d->win))) {
		int min, nat, w, h;
		gtk_widget_get_preferred_width(rich_bar(d->rich), &min, &nat);
		gtk_window_get_default_size(d->win, &w, &h);
		if (nat > w)
			gtk_window_set_default_size(d->win, nat, h);
	}
	gtk_widget_set_visible(rich_ruler(d->rich), d->ruler);
	frame_style(d);
	doc_apply(d);
}

static void rich_off(Doc *d)
{
	if (!d->rich)
		return;
	rich_free(d->rich, TRUE);
	d->rich = NULL;
	gtk_style_context_remove_class(gtk_widget_get_style_context(GTK_WIDGET(d->view)), "g4text-rich");
	gtk_source_view_set_auto_indent(d->view, TRUE);
	frame_style(d);
	doc_apply(d);
}

/* Format's Make Plain Text or Make Rich Text, for the window in front. */
static void kind_menu(Doc *d)
{
	static int shown = -1;
	int rich = d && d->rich;
	if (rich == shown)
		return;
	shown = rich;
	GMenu *m = g4_menu_part(text_app, "kind");
	g_menu_remove_all(m);
	GMenuItem *it = g_menu_item_new(rich ? "Make Plain Text" : "Make Rich Text", "win.rich-text");
	g_menu_item_set_attribute(it, "accel", "s", "<Primary><Shift>t");
	g_menu_append_item(m, it);
	g_object_unref(it);
}

/* A saved document made rich or plain keeps its folder but not its file: saving asks
 * where, with the new kind's name (Notes.rtf from Notes.txt). */
static void rename_for(Doc *d, const char *ending)
{
	if (!d->path)
		return;
	g_autofree char *base = g_path_get_basename(d->path);
	char *dot = strrchr(base, '.');
	if (dot && dot != base)
		*dot = 0;
	g_free(last_dir);
	last_dir = g_path_get_dirname(d->path);
	g_free(d->name);
	d->name = g_strconcat(base, ending, NULL);
	g_clear_pointer(&d->path, g_free);
	d->exists = FALSE;
}

static void cmd_rich(Doc *d)
{
	if (d->loading || d->big)
		return;
	if (d->rich) {
		if (ask(d->win, "Convert this document to plain text?",
			"Making it plain loses all its text styles (such as fonts and colours) and its paragraph formats.",
			"Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_ACCEPT, NULL) != GTK_RESPONSE_ACCEPT)
			return;
		rich_off(d);
		rename_for(d, ".txt");
	} else {
		rich_on(d);
		rename_for(d, ".rtf");
	}
	if (gtk_text_buffer_get_char_count(tb(d)))
		gtk_text_buffer_set_modified(tb(d), TRUE);
	doc_title(d);
	doc_status(d);
	language_later(d);
	kind_menu(d);
}

static void cmd_ruler(Doc *d)
{
	if (!d->rich)
		return;
	d->ruler = !d->ruler;
	gtk_widget_set_visible(rich_ruler(d->rich), d->ruler);
	doc_apply(d);
}

/* ---- Find and replace ---- */

static void find_count(Doc *d)
{
	if (d->replaced)
		return;
	const char *text = gtk_entry_get_text(GTK_ENTRY(d->find_entry));
	if (!*text) {
		gtk_label_set_text(GTK_LABEL(d->find_count), "");
		return;
	}
	int n = gtk_source_search_context_get_occurrences_count(d->search);
	GtkTextIter s, e;
	gtk_text_buffer_get_selection_bounds(tb(d), &s, &e);
	int at = n > 0 ? gtk_source_search_context_get_occurrence_position(d->search, &s, &e) : 0;
	char buf[64] = "";
	if (n == 0)
		g_snprintf(buf, sizeof buf, "Not found");
	else if (n > 0 && at > 0)
		g_snprintf(buf, sizeof buf, "%d of %d", at, n);
	else if (n > 0)
		g_snprintf(buf, sizeof buf, "%d found", n);
	gtk_label_set_text(GTK_LABEL(d->find_count), buf);
}

static void on_count(GObject *o, GParamSpec *p, Doc *d) { (void)o; (void)p; find_count(d); }

static void find_settings(Doc *d)
{
	GtkSourceSearchSettings *ss = gtk_source_search_context_get_settings(d->search);
	const char *text = gtk_entry_get_text(GTK_ENTRY(d->find_entry));
	if (g_strcmp0(gtk_source_search_settings_get_search_text(ss), *text ? text : NULL))
		gtk_source_search_settings_set_search_text(ss, *text ? text : NULL);
	gtk_source_search_settings_set_case_sensitive(ss,
		gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(d->case_check)));
	gtk_source_search_settings_set_wrap_around(ss, TRUE);
}

/* The next (or previous) match, selected and shown. Typing in the field looks from
 * the start of the selection, so the match grows with what's typed. */
static gboolean find_run(Doc *d, gboolean back, gboolean typing)
{
	d->replaced = FALSE;
	find_settings(d);
	GtkStyleContext *sc = gtk_widget_get_style_context(d->find_entry);
	if (!*gtk_entry_get_text(GTK_ENTRY(d->find_entry))) {
		gtk_style_context_remove_class(sc, "error");
		find_count(d);
		return FALSE;
	}
	GtkTextIter s, e, ms, me;
	gboolean wrapped = FALSE, found;
	gtk_text_buffer_get_selection_bounds(tb(d), &s, &e);
	if (back)
		found = gtk_source_search_context_backward(d->search, &s, &ms, &me, &wrapped);
	else
		found = gtk_source_search_context_forward(d->search, typing ? &s : &e, &ms, &me, &wrapped);
	if (found) {
		gtk_text_buffer_select_range(tb(d), &ms, &me);
		gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view), gtk_text_buffer_get_insert(tb(d)), 0.15, FALSE, 0, 0);
		gtk_style_context_remove_class(sc, "error");
	} else {
		gtk_style_context_add_class(sc, "error");
	}
	find_count(d);
	return found;
}

static void find_show(Doc *d, gboolean replace)
{
	gtk_source_search_context_set_highlight(d->search, TRUE);
	gtk_widget_show(d->find);
	if (replace)
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->replace_check), TRUE);
	/* Selected text (on one line) is what to look for. */
	GtkTextIter s, e;
	if (gtk_text_buffer_get_selection_bounds(tb(d), &s, &e) && gtk_text_iter_get_line(&s) == gtk_text_iter_get_line(&e)) {
		g_autofree char *sel = gtk_text_buffer_get_text(tb(d), &s, &e, TRUE);
		if (strlen(sel) < 200)
			gtk_entry_set_text(GTK_ENTRY(d->find_entry), sel);
	}
	find_settings(d);
	gtk_widget_grab_focus(d->find_entry);
	gtk_editable_select_region(GTK_EDITABLE(d->find_entry), 0, -1);
	find_count(d);
}

static void find_hide(Doc *d)
{
	gtk_widget_hide(d->find);
	gtk_source_search_context_set_highlight(d->search, FALSE);
	gtk_widget_grab_focus(GTK_WIDGET(d->view));
}

static void find_next(Doc *d, gboolean back)
{
	if (!*gtk_entry_get_text(GTK_ENTRY(d->find_entry))) {
		find_show(d, FALSE);
		return;
	}
	find_run(d, back, FALSE);
}

static void use_selection(Doc *d)
{
	GtkTextIter s, e;
	if (!gtk_text_buffer_get_selection_bounds(tb(d), &s, &e))
		return;
	g_autofree char *sel = gtk_text_buffer_get_text(tb(d), &s, &e, TRUE);
	gtk_entry_set_text(GTK_ENTRY(d->find_entry), sel);
	find_settings(d);
	find_count(d);
}

static void replace_one(Doc *d)
{
	if (d->loading)
		return;
	find_settings(d);
	GtkTextIter s, e, ms, me;
	gboolean wrapped;
	gtk_text_buffer_get_selection_bounds(tb(d), &s, &e);
	/* Replace the selection if it is a match; then on to the next. */
	if (gtk_source_search_context_forward(d->search, &s, &ms, &me, &wrapped) &&
	    gtk_text_iter_equal(&ms, &s) && gtk_text_iter_equal(&me, &e)) {
		const char *with = gtk_entry_get_text(GTK_ENTRY(d->replace_entry));
		g_autoptr(GError) err = NULL;
		if (gtk_source_search_context_replace(d->search, &ms, &me, with, -1, &err))
			gtk_text_buffer_select_range(tb(d), &me, &me);
	}
	find_run(d, FALSE, FALSE);
}

static void replace_all(Doc *d)
{
	if (d->loading)
		return;
	find_settings(d);
	if (!*gtk_entry_get_text(GTK_ENTRY(d->find_entry)))
		return;
	g_autoptr(GError) err = NULL;
	guint n = gtk_source_search_context_replace_all(d->search, gtk_entry_get_text(GTK_ENTRY(d->replace_entry)),
							-1, &err);
	char buf[64];
	g_snprintf(buf, sizeof buf, n == 1 ? "Replaced 1" : "Replaced %u", n);
	gtk_label_set_text(GTK_LABEL(d->find_count), n ? buf : "Not found");
	d->replaced = n > 0;
}

static void on_find_changed(GtkSearchEntry *e, Doc *d) { (void)e; find_run(d, FALSE, TRUE); }
static void on_find_prev(GtkButton *b, Doc *d) { (void)b; find_run(d, TRUE, FALSE); }
static void on_find_next(GtkButton *b, Doc *d) { (void)b; find_run(d, FALSE, FALSE); }
static void on_find_done(GtkButton *b, Doc *d) { (void)b; find_hide(d); }
static void on_replace(GtkButton *b, Doc *d) { (void)b; replace_one(d); }
static void on_replace_all(GtkButton *b, Doc *d) { (void)b; replace_all(d); }
static void on_case(GtkToggleButton *b, Doc *d) { (void)b; find_settings(d); find_count(d); }

static void on_replace_toggled(GtkToggleButton *b, Doc *d)
{
	gtk_widget_set_visible(d->replace_row, gtk_toggle_button_get_active(b));
}

static gboolean on_find_key(GtkWidget *wd, GdkEventKey *e, Doc *d)
{
	if (e->keyval == GDK_KEY_Escape) {
		find_hide(d);
		return TRUE;
	}
	if (e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter) {
		if (wd == d->replace_entry)
			replace_one(d);
		else
			find_run(d, (e->state & GDK_SHIFT_MASK) != 0, FALSE);
		return TRUE;
	}
	return FALSE;
}

static GtkWidget *small_button(const char *label, const char *tip, GCallback cb, Doc *d)
{
	GtkWidget *b = gtk_button_new_with_label(label);
	if (tip)
		gtk_widget_set_tooltip_text(b, tip);
	g_signal_connect(b, "clicked", cb, d);
	return b;
}

static GtkWidget *find_bar(Doc *d)
{
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "find-bar");
	GtkSizeGroup *ends = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	d->replace_check = gtk_check_button_new_with_label("Replace");
	g_signal_connect(d->replace_check, "toggled", G_CALLBACK(on_replace_toggled), d);
	d->case_check = gtk_check_button_new_with_label("Match Case");
	g_signal_connect(d->case_check, "toggled", G_CALLBACK(on_case), d);
	gtk_box_pack_start(GTK_BOX(row), d->replace_check, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), d->case_check, FALSE, FALSE, 0);
	d->find_entry = gtk_search_entry_new();
	gtk_entry_set_width_chars(GTK_ENTRY(d->find_entry), 18);
	gtk_entry_set_placeholder_text(GTK_ENTRY(d->find_entry), "Find");
	g_signal_connect(d->find_entry, "search-changed", G_CALLBACK(on_find_changed), d);
	g_signal_connect(d->find_entry, "key-press-event", G_CALLBACK(on_find_key), d);
	d->find_count = gtk_label_new("");
	gtk_label_set_width_chars(GTK_LABEL(d->find_count), 10);
	gtk_label_set_xalign(GTK_LABEL(d->find_count), 1);
	gtk_style_context_add_class(gtk_widget_get_style_context(d->find_count), "find-count");
	GtkWidget *ends1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *pair = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(pair), "linked");
	gtk_box_pack_start(GTK_BOX(pair), small_button("◀", "Previous (Shift-Return)", G_CALLBACK(on_find_prev), d),
			   FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pair), small_button("▶", "Next (Return)", G_CALLBACK(on_find_next), d),
			   FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ends1), pair, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ends1), small_button("Done", NULL, G_CALLBACK(on_find_done), d), FALSE, FALSE, 0);
	gtk_size_group_add_widget(ends, ends1);
	gtk_box_pack_end(GTK_BOX(row), ends1, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(row), d->find_entry, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(row), d->find_count, FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(bar), row, FALSE, FALSE, 0);

	d->replace_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	d->replace_entry = gtk_entry_new();
	gtk_entry_set_width_chars(GTK_ENTRY(d->replace_entry), 18);
	gtk_entry_set_placeholder_text(GTK_ENTRY(d->replace_entry), "Replace with");
	g_signal_connect(d->replace_entry, "key-press-event", G_CALLBACK(on_find_key), d);
	GtkWidget *ends2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_box_pack_start(GTK_BOX(ends2), small_button("Replace", "Replace this one, and find the next (Return)",
							G_CALLBACK(on_replace), d), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(ends2), small_button("All", "Replace every one", G_CALLBACK(on_replace_all), d),
			   FALSE, FALSE, 0);
	gtk_size_group_add_widget(ends, ends2);
	g_object_unref(ends);
	gtk_box_pack_end(GTK_BOX(d->replace_row), ends2, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(d->replace_row), d->replace_entry, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), d->replace_row, FALSE, FALSE, 0);

	gtk_widget_show_all(bar);
	gtk_widget_hide(d->replace_row);
	gtk_widget_set_no_show_all(bar, TRUE);
	gtk_widget_set_no_show_all(d->replace_row, TRUE);
	gtk_widget_hide(bar);
	return bar;
}

/* ---- Go to Line ---- */

static void go_to_line(Doc *d, int line)
{
	GtkTextIter it;
	gtk_text_buffer_get_iter_at_line(tb(d), &it, MAX(line - 1, 0));
	gtk_text_buffer_place_cursor(tb(d), &it);
	gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view), gtk_text_buffer_get_insert(tb(d)), 0.25, TRUE, 0, 0.3);
	gtk_widget_grab_focus(GTK_WIDGET(d->view));
}

static void cmd_goto(Doc *d)
{
	GtkWidget *dlg = gtk_dialog_new_with_buttons("Go to Line", d->win,
						     GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						     "_Cancel", GTK_RESPONSE_CANCEL, "_Go", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	g_object_set(box, "margin", 12, NULL);
	int lines = gtk_text_buffer_get_line_count(tb(d));
	g_autofree char *label = g_strdup_printf("Line (1 to %d):", lines);
	GtkWidget *entry = gtk_entry_new();
	gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(entry), 8);
	gtk_box_pack_start(GTK_BOX(box), gtk_label_new(label), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), entry, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dlg))), box);
	gtk_widget_show_all(box);
	if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
		int n = atoi(gtk_entry_get_text(GTK_ENTRY(entry)));
		if (n > 0)
			go_to_line(d, n);
	}
	gtk_widget_destroy(dlg);
}

/* ---- Commands ---- */

static void cmd_new(Doc *d) { (void)d; text_new_window(); }

static void cmd_close(Doc *d)
{
	if (doc_may_close(d)) {
		remember_size(d);
		gtk_widget_destroy(GTK_WIDGET(d->win));
	}
}

static void cmd_save(Doc *d) { doc_save(d); }
static void cmd_save_as(Doc *d) { doc_save_as(d); }

static void cmd_revert(Doc *d)
{
	if (!d->exists || !edited(d))
		return;
	g_autofree char *what = g_strdup_printf("Revert “%s” to the version last saved?", d->name);
	if (ask(d->win, what, "Your current changes will be lost.", "_Cancel", GTK_RESPONSE_CANCEL, "_Revert",
		GTK_RESPONSE_ACCEPT, NULL) == GTK_RESPONSE_ACCEPT)
		reload(d);
}

/* ---- Printing: the text in the window's font, wrapped to the paper, over as many pages as it needs, with
 * its line numbers if the window shows them and its syntax colours if they're on and light enough for
 * paper (a rich document: its styles and colours); through GTK's print dialog (g4print.h), whose Print to
 * File makes a PDF with no printer ---- */

static void print_begin(GtkPrintOperation *op, GtkPrintContext *pc, GtkSourcePrintCompositor *c)
{
	while (!gtk_source_print_compositor_paginate(c, pc))
		;
	gtk_print_operation_set_n_pages(op, gtk_source_print_compositor_get_n_pages(c));
}

static void print_page(GtkPrintOperation *op, GtkPrintContext *pc, int page, GtkSourcePrintCompositor *c)
{
	(void)op;
	gtk_source_print_compositor_draw_page(c, pc, page);
}

static void cmd_print(Doc *d)
{
	if (d->loading)
		return;
	GtkSourcePrintCompositor *c = gtk_source_print_compositor_new_from_view(d->view);
	gboolean light = scheme && strcmp(gtk_source_style_scheme_get_id(scheme), "g4linux-dark") != 0;
	/* (a rich document's bold, italic, underlining and colours are tags, which the compositor prints
	 * only with "syntax" on; its fonts, sizes and alignment it doesn't print: the body font throughout) */
	gtk_source_print_compositor_set_highlight_syntax(c, d->rich || (settings.colours && light && !d->big));
	gtk_source_print_compositor_set_print_line_numbers(c, settings.line_numbers && !d->big ? 1 : 0);
	gtk_source_print_compositor_set_wrap_mode(c, GTK_WRAP_WORD_CHAR);
	gtk_source_print_compositor_set_print_footer(c, TRUE);
	gtk_source_print_compositor_set_footer_format(c, FALSE, NULL, "%N of %Q", NULL);
	GtkPrintOperation *op = gtk_print_operation_new();
	g4_print_prepare(op, d->name);
	g_signal_connect(op, "begin-print", G_CALLBACK(print_begin), c);
	g_signal_connect(op, "draw-page", G_CALLBACK(print_page), c);
	g4_print_run(op, d->win);
	g_object_unref(op);
	g_object_unref(c);
}

/* Quit: every document with changes asks first; Cancel stops quitting. */
static void cmd_quit(Doc *d)
{
	(void)d;
	GList *docs = all_docs();
	for (GList *l = docs; l; l = l->next)
		if (!doc_may_close(l->data)) {
			g_list_free(docs);
			return;
		}
	if (docs)
		remember_size(docs->data);
	for (GList *l = docs; l; l = l->next)
		gtk_widget_destroy(GTK_WIDGET(((Doc *)l->data)->win));
	g_list_free(docs);
	/* Then end, rather than stay running a while as after the last window closes (linger.h). */
	g_application_quit(G_APPLICATION(text_app));
}

void text_quit(void)
{
	cmd_quit(NULL);
}

static void cmd_undo(Doc *d)
{
	if (gtk_source_buffer_can_undo(d->buf)) {
		gtk_source_buffer_undo(d->buf);
		gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view), gtk_text_buffer_get_insert(tb(d)), 0.1, FALSE, 0, 0);
	}
}

static void cmd_redo(Doc *d)
{
	if (gtk_source_buffer_can_redo(d->buf)) {
		gtk_source_buffer_redo(d->buf);
		gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->view), gtk_text_buffer_get_insert(tb(d)), 0.1, FALSE, 0, 0);
	}
}

/* Cut, Copy, Paste and Select All act where the typing goes: the text or a field. */
static void clip(Doc *d, const char *signal)
{
	GtkWidget *f = gtk_window_get_focus(d->win);
	if (f && (GTK_IS_ENTRY(f) || GTK_IS_TEXT_VIEW(f)))
		g_signal_emit_by_name(f, signal);
}

static void cmd_cut(Doc *d) { clip(d, "cut-clipboard"); }
static void cmd_copy(Doc *d) { clip(d, "copy-clipboard"); }
static void cmd_paste(Doc *d) { clip(d, "paste-clipboard"); }

static void cmd_select_all(Doc *d)
{
	GtkWidget *f = gtk_window_get_focus(d->win);
	if (f && GTK_IS_ENTRY(f))
		gtk_editable_select_region(GTK_EDITABLE(f), 0, -1);
	else
		g_signal_emit_by_name(d->view, "select-all", TRUE);
}

static void cmd_find(Doc *d) { find_show(d, FALSE); }
static void cmd_replace(Doc *d) { find_show(d, TRUE); }
static void cmd_find_next(Doc *d) { find_next(d, FALSE); }
static void cmd_find_prev(Doc *d) { find_next(d, TRUE); }
static void cmd_use_selection(Doc *d) { use_selection(d); }

static gboolean mono_only(const PangoFontFamily *family, const PangoFontFace *face, gpointer data)
{
	(void)face; (void)data;
	return pango_font_family_is_monospace((PangoFontFamily *)family);
}

/* Format > Font…: in a rich document, the selection's (or what's typed next); in a plain
 * one, every plain window's. */
static void cmd_font_rich(Doc *d)
{
	GtkWidget *dlg = gtk_font_chooser_dialog_new("Font", d->win);
	GtkFontChooser *fc = GTK_FONT_CHOOSER(dlg);
	gtk_font_chooser_set_level(fc, GTK_FONT_CHOOSER_LEVEL_FAMILY | GTK_FONT_CHOOSER_LEVEL_SIZE);
	g_autofree char *fam = desktop_family();
	g_autofree char *cur = g_strdup_printf("%s 12", fam);
	gtk_font_chooser_set_font(fc, cur);
	if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
		PangoFontDescription *fd = gtk_font_chooser_get_font_desc(fc);
		if (fd) {
			rich_set_font(d->rich, pango_font_description_get_family(fd),
				      (double)pango_font_description_get_size(fd) / PANGO_SCALE);
			pango_font_description_free(fd);
		}
	}
	gtk_widget_destroy(dlg);
}

static void cmd_font(Doc *d)
{
	if (d->rich) {
		cmd_font_rich(d);
		return;
	}
	GtkWidget *dlg = gtk_font_chooser_dialog_new(settings.mono ? "Fixed-Width Font" : "Font", d->win);
	GtkFontChooser *fc = GTK_FONT_CHOOSER(dlg);
	gtk_font_chooser_set_level(fc, GTK_FONT_CHOOSER_LEVEL_FAMILY | GTK_FONT_CHOOSER_LEVEL_SIZE);
	if (settings.mono)
		gtk_font_chooser_set_filter_func(fc, mono_only, NULL, NULL);
	g_autofree char *fam = current_family();
	g_autofree char *cur = g_strdup_printf("%s %d", fam, settings.font_size);
	gtk_font_chooser_set_font(fc, cur);
	if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK) {
		PangoFontDescription *fd = gtk_font_chooser_get_font_desc(fc);
		if (fd) {
			const char *f = pango_font_description_get_family(fd);
			int size = pango_font_description_get_size(fd) / PANGO_SCALE;
			if (f && *f) {
				char **slot = settings.mono ? &settings.mono_font : &settings.font;
				g_free(*slot);
				*slot = g_strdup(f);
			}
			if (size >= 6 && size <= 72)
				settings.font_size = size;
			pango_font_description_free(fd);
			settings_changed();
		}
	}
	gtk_widget_destroy(dlg);
}

static void zoom(int step)
{
	static const int sizes[] = {8, 9, 10, 11, 12, 13, 14, 16, 18, 20, 24, 28, 32, 36, 48, 64, 72};
	int n = G_N_ELEMENTS(sizes), now = settings.font_size, to = now;
	if (step == 0)
		to = DEFAULT_SIZE;
	else if (step > 0) {
		for (int i = 0; i < n && to == now; i++)
			if (sizes[i] > now)
				to = sizes[i];
	} else {
		for (int i = n - 1; i >= 0 && to == now; i--)
			if (sizes[i] < now)
				to = sizes[i];
	}
	if (to != now) {
		settings.font_size = to;
		settings_changed();
	}
}

/* (a rich document's Bigger and Smaller are its words', as TextEdit's) */
static void cmd_bigger(Doc *d) { if (d->rich) rich_command(d->rich, "bigger"); else zoom(1); }
static void cmd_smaller(Doc *d) { if (d->rich) rich_command(d->rich, "smaller"); else zoom(-1); }
static void cmd_actual(Doc *d) { if (!d->rich) zoom(0); }
static void cmd_bold(Doc *d) { if (d->rich) rich_command(d->rich, "bold"); }
static void cmd_italic(Doc *d) { if (d->rich) rich_command(d->rich, "italic"); }
static void cmd_underline(Doc *d) { if (d->rich) rich_command(d->rich, "underline"); }
static void cmd_strike(Doc *d) { if (d->rich) rich_command(d->rich, "strikethrough"); }
static void cmd_font_bigger(Doc *d) { if (d->rich) rich_command(d->rich, "bigger"); }
static void cmd_font_smaller(Doc *d) { if (d->rich) rich_command(d->rich, "smaller"); }

static void act_align(GSimpleAction *a, GVariant *v, gpointer data)
{
	(void)a;
	Doc *d = data;
	if (d->rich)
		rich_command(d->rich, g_variant_get_string(v, NULL));
}

/* Format's and View's ticks: settings, for every window (settings_changed shows them in each). */
static void act_toggle(GSimpleAction *a, GVariant *v, gpointer data)
{
	(void)data;
	const char *name = g_action_get_name(G_ACTION(a));
	gboolean on = g_variant_get_boolean(v);
	if (!strcmp(name, "mono"))
		settings.mono = on;
	else if (!strcmp(name, "wrap"))
		settings.wrap = on;
	else if (!strcmp(name, "numbers"))
		settings.line_numbers = on;
	else if (!strcmp(name, "colours"))
		settings.colours = on;
	settings_changed();
}

static void act_tab_width(GSimpleAction *a, GVariant *v, gpointer data)
{
	(void)a;
	(void)data;
	settings.tab_width = atoi(g_variant_get_string(v, NULL));
	settings_changed();
}

/* Line endings and the encoding to save in: this document's, so it counts as a change. */
static void act_eol(GSimpleAction *a, GVariant *v, gpointer data)
{
	Doc *d = data;
	Eol e = g_variant_get_int32(v);
	if (d->loading || e < 0 || e >= EOL_COUNT || e == d->fmt.eol)
		return;
	d->fmt.eol = e;
	g_simple_action_set_state(a, v);
	gtk_text_buffer_set_modified(tb(d), TRUE);
	doc_status(d);
}

static void act_enc(GSimpleAction *a, GVariant *v, gpointer data)
{
	Doc *d = data;
	Enc e = g_variant_get_int32(v);
	if (d->loading || e < 0 || e > ENC_UTF16LE || e == d->fmt.enc || (e == ENC_UTF16LE && d->fmt.enc == ENC_UTF16BE))
		return;
	d->fmt.enc = e;
	d->fmt.bom = e == ENC_UTF16LE;
	g_simple_action_set_state(a, v);
	gtk_text_buffer_set_modified(tb(d), TRUE);
	doc_status(d);
}

/* Read the file again as another encoding: for an old file Text guessed wrong. */
static void act_reopen(GSimpleAction *a, GVariant *v, gpointer data)
{
	(void)a;
	Doc *d = data;
	Enc e = g_variant_get_int32(v);
	if (e < 0 || e > ENC_MAC_ROMAN || !d->path || !d->exists || d->loading)
		return;
	if (edited(d)) {
		g_autofree char *what = g_strdup_printf("Reopen “%s” in another encoding?", d->name);
		if (ask(d->win, what, "Your changes since it was saved will be lost.", "_Cancel", GTK_RESPONSE_CANCEL,
			"_Reopen", GTK_RESPONSE_ACCEPT, NULL) != GTK_RESPONSE_ACCEPT)
			return;
	}
	g_autofree char *path = g_strdup(d->path);
	doc_open(d, path, e, 0, FALSE, d->win);
}

/* ---- Menus: the menu bar's (g4menu.h); each item an action of the document's window, win.* ---- */

/* (an action's state, if it has one, and whether it can be chosen) */
static void set_state(Doc *d, const char *name, GVariant *v, gboolean enabled)
{
	GAction *a = g_action_map_lookup_action(G_ACTION_MAP(d->win), name);
	if (!a) {
		if (v)
			g_variant_unref(g_variant_ref_sink(v));
		return;
	}
	if (v)
		g_simple_action_set_state(G_SIMPLE_ACTION(a), v);
	g_simple_action_set_enabled(G_SIMPLE_ACTION(a), enabled);
}

#define DOC_ACTION(name, cmd) \
	static void act_##name(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; cmd(d); }
DOC_ACTION(new, cmd_new)
DOC_ACTION(open, cmd_open)
DOC_ACTION(close, cmd_close)
DOC_ACTION(save, cmd_save)
DOC_ACTION(save_as, cmd_save_as)
DOC_ACTION(revert, cmd_revert)
DOC_ACTION(print, cmd_print)
DOC_ACTION(undo, cmd_undo)
DOC_ACTION(redo, cmd_redo)
DOC_ACTION(cut, cmd_cut)
DOC_ACTION(copy, cmd_copy)
DOC_ACTION(paste, cmd_paste)
DOC_ACTION(select_all, cmd_select_all)
DOC_ACTION(find, cmd_find)
DOC_ACTION(replace, cmd_replace)
DOC_ACTION(find_next, cmd_find_next)
DOC_ACTION(find_prev, cmd_find_prev)
DOC_ACTION(use_selection, cmd_use_selection)
DOC_ACTION(go_to, cmd_goto)
DOC_ACTION(font, cmd_font)
DOC_ACTION(bigger, cmd_bigger)
DOC_ACTION(smaller, cmd_smaller)
DOC_ACTION(actual, cmd_actual)
DOC_ACTION(rich_text, cmd_rich)
DOC_ACTION(ruler, cmd_ruler)
DOC_ACTION(bold, cmd_bold)
DOC_ACTION(italic, cmd_italic)
DOC_ACTION(underline, cmd_underline)
DOC_ACTION(strike, cmd_strike)
DOC_ACTION(font_bigger, cmd_font_bigger)
DOC_ACTION(font_smaller, cmd_font_smaller)

static const GActionEntry doc_actions[] = {
	{"new", act_new, NULL, NULL, NULL, {0}}, {"open", act_open, NULL, NULL, NULL, {0}},
	{"close", act_close, NULL, NULL, NULL, {0}}, {"save", act_save, NULL, NULL, NULL, {0}},
	{"save-as", act_save_as, NULL, NULL, NULL, {0}}, {"revert", act_revert, NULL, NULL, NULL, {0}},
	{"print", act_print, NULL, NULL, NULL, {0}},
	{"undo", act_undo, NULL, NULL, NULL, {0}}, {"redo", act_redo, NULL, NULL, NULL, {0}},
	{"cut", act_cut, NULL, NULL, NULL, {0}}, {"copy", act_copy, NULL, NULL, NULL, {0}},
	{"paste", act_paste, NULL, NULL, NULL, {0}}, {"select-all", act_select_all, NULL, NULL, NULL, {0}},
	{"find", act_find, NULL, NULL, NULL, {0}}, {"replace", act_replace, NULL, NULL, NULL, {0}},
	{"find-next", act_find_next, NULL, NULL, NULL, {0}}, {"find-previous", act_find_prev, NULL, NULL, NULL, {0}},
	{"use-selection", act_use_selection, NULL, NULL, NULL, {0}}, {"go-to-line", act_go_to, NULL, NULL, NULL, {0}},
	{"font", act_font, NULL, NULL, NULL, {0}},
	{"mono", NULL, NULL, "false", act_toggle, {0}}, {"wrap", NULL, NULL, "false", act_toggle, {0}},
	{"tab", NULL, "s", "'4'", act_tab_width, {0}},
	{"eol", NULL, "i", "0", act_eol, {0}}, {"enc", NULL, "i", "0", act_enc, {0}},
	{"reopen", act_reopen, "i", NULL, NULL, {0}},
	{"bigger", act_bigger, NULL, NULL, NULL, {0}}, {"smaller", act_smaller, NULL, NULL, NULL, {0}},
	{"actual-size", act_actual, NULL, NULL, NULL, {0}},
	{"numbers", NULL, NULL, "false", act_toggle, {0}}, {"colours", NULL, NULL, "false", act_toggle, {0}},
	{"rich-text", act_rich_text, NULL, NULL, NULL, {0}}, {"ruler", act_ruler, NULL, "true", NULL, {0}},
	{"bold", act_bold, NULL, NULL, NULL, {0}}, {"italic", act_italic, NULL, NULL, NULL, {0}},
	{"underline", act_underline, NULL, NULL, NULL, {0}}, {"strikethrough", act_strike, NULL, NULL, NULL, {0}},
	{"font-bigger", act_font_bigger, NULL, NULL, NULL, {0}}, {"font-smaller", act_font_smaller, NULL, NULL, NULL, {0}},
	{"align", act_align, "s", NULL, NULL, {0}},
};

static void act_quit(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; cmd_quit(NULL); }
static void act_clear_recent(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_clear_recent(); }

static const GActionEntry app_actions[] = {
	{"quit", act_quit, NULL, NULL, NULL, {0}},
	{"open-recent", act_open_recent, "s", NULL, NULL, {0}}, {"clear-recent", act_clear_recent, NULL, NULL, NULL, {0}},
};

/* (Command-H hides Text, as on the Mac; Find and Replace is Option-Command-F, TextEdit's) */
static const G4Menu menu[] = {
	{"Text", NULL, NULL},
	{"Hide Text", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Text", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New", "win.new", "<Primary>n"}, {"Open…", "win.open", "<Primary>o"}, {"+Open Recent", "recent", NULL},
	{"-", NULL, NULL},
	{"Close", "win.close", "<Primary>w"}, {"Save", "win.save", "<Primary>s"},
	{"Save As…", "win.save-as", "<Primary><Shift>s"}, {"Revert to Saved", "win.revert", NULL},
	{"-", NULL, NULL}, {"Print…", "win.print", "<Primary>p"},
	{"Edit", NULL, NULL},
	{"Undo", "win.undo", "<Primary>z"}, {"Redo", "win.redo", "<Primary><Shift>z"}, {"-", NULL, NULL},
	{"Cut", "win.cut", "<Primary>x"}, {"Copy", "win.copy", "<Primary>c"}, {"Paste", "win.paste", "<Primary>v"},
	{"Select All", "win.select-all", "<Primary>a"}, {"-", NULL, NULL},
	{"{Find", NULL, NULL},
	{"Find…", "win.find", "<Primary>f"}, {"Find and Replace…", "win.replace", "<Primary><Alt>f"},
	{"Find Next", "win.find-next", "<Primary>g"}, {"Find Previous", "win.find-previous", "<Primary><Shift>g"},
	{"Use Selection for Find", "win.use-selection", "<Primary>e"},
	{"}", NULL, NULL},
	{"Go to Line…", "win.go-to-line", "<Primary>l"},
	{"Format", NULL, NULL},
	{"Font…", "win.font", "<Primary>t"},
	{"{Font", NULL, NULL},
	{"Bold", "win.bold", "<Primary>b"}, {"Italic", "win.italic", "<Primary>i"}, {"Underline", "win.underline", "<Primary>u"},
	{"Strikethrough", "win.strikethrough", NULL}, {"-", NULL, NULL},
	{"Bigger", "win.font-bigger", "<Primary>plus"}, {"Smaller", "win.font-smaller", "<Primary>minus"},
	{"}", NULL, NULL},
	{"{Text", NULL, NULL},
	{"Align Left", "win.align::left", "<Primary>braceleft"}, {"Centre", "win.align::centre", "<Primary>bar"},
	{"Justify", "win.align::justify", NULL}, {"Align Right", "win.align::right", "<Primary>braceright"},
	{"-", NULL, NULL}, {"Show Ruler", "win.ruler", "<Primary>r"},
	{"}", NULL, NULL}, {"-", NULL, NULL},
	{"=", "kind", NULL}, {"-", NULL, NULL},
	{"Fixed-Width Font", "win.mono", NULL},
	{"Wrap to Window", "win.wrap", NULL},
	{"{Tab Width", NULL, NULL},
	{"2 Spaces", "win.tab::2", NULL}, {"4 Spaces", "win.tab::4", NULL}, {"8 Spaces", "win.tab::8", NULL},
	{"}", NULL, NULL}, {"-", NULL, NULL},
	{"+Line Endings", "eol", NULL}, {"+Text Encoding", "enc", NULL}, {"+Reopen with Encoding", "reopen", NULL},
	{"View", NULL, NULL},
	{"Bigger", "win.bigger", "<Primary>plus"}, {"Smaller", "win.smaller", "<Primary>minus"},
	{"Actual Size", "win.actual-size", "<Primary>0"}, {"-", NULL, NULL},
	{"Line Numbers", "win.numbers", NULL}, {"Syntax Colours", "win.colours", NULL},
};

/* (a choice of each: its names are Text's own, enc_name and eol_name) */
static void fill_choices(const char *part, const char *action, int n, const char *(*name)(int))
{
	GMenu *m = g4_menu_part(text_app, part);
	for (int i = 0; i < n; i++) {
		GMenuItem *it = g_menu_item_new(name(i), NULL);
		g_menu_item_set_action_and_target_value(it, action, g_variant_new_int32(i));
		g_menu_append_item(m, it);
		g_object_unref(it);
	}
}

static const char *eol_label(int i) { return eol_name((Eol)i); }
static const char *enc_label(int i) { return enc_name((Enc)i); }

static void menus_install(void)
{
	g_action_map_add_action_entries(G_ACTION_MAP(text_app), app_actions, G_N_ELEMENTS(app_actions), NULL);
	g4_menus_set(text_app, menu, G_N_ELEMENTS(menu));
	fill_choices("eol", "win.eol", EOL_COUNT, eol_label);
	fill_choices("enc", "win.enc", ENC_UTF16LE + 1, enc_label);
	fill_choices("reopen", "win.reopen", ENC_MAC_ROMAN + 1, enc_label);
	g_menu_append(g4_menu_part(text_app, "recent"), "Clear Menu", "app.clear-recent");
	kind_menu(NULL);
}

/* ---- Keys: Control, or Command (the Mac's key, Super here), as on the Mac ---- */

/* The key's own symbol: what it types without Shift (Ctrl-Shift-= is "=" here). */
static guint plain_key(GdkEventKey *e)
{
	guint kv = 0;
	GdkKeymap *km = gdk_keymap_get_for_display(gdk_window_get_display(e->window));
	if (!gdk_keymap_translate_keyboard_state(km, e->hardware_keycode, 0, e->group, &kv, NULL, NULL, NULL))
		kv = e->keyval;
	return gdk_keyval_to_lower(kv);
}

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, Doc *d)
{
	(void)wd;
	if (d->rich && gtk_window_get_focus(d->win) == GTK_WIDGET(d->view) && rich_key(d->rich, e))
		return TRUE;    /* Return in a list: the next item */
	GdkModifierType m = e->state;
	gboolean cmd = (m & (GDK_SUPER_MASK | GDK_MOD4_MASK)) != 0;
	gboolean ctrl = (m & GDK_CONTROL_MASK) != 0, shift = (m & GDK_SHIFT_MASK) != 0;
	if ((cmd || ctrl) && (m & GDK_MOD1_MASK) && plain_key(e) == GDK_KEY_f) {
		cmd_replace(d);   /* Option-Command-F: Find and Replace, TextEdit's key */
		return TRUE;
	}
	if (!(cmd || ctrl) || (m & GDK_MOD1_MASK))
		return FALSE;
	GtkWidget *focus = gtk_window_get_focus(d->win);
	gboolean in_field = focus && GTK_IS_ENTRY(focus);
	guint k = plain_key(e);
	if (e->keyval == GDK_KEY_KP_Add)
		k = GDK_KEY_plus;
	else if (e->keyval == GDK_KEY_KP_Subtract)
		k = GDK_KEY_minus;

	if (d->rich && !in_field) {
		/* TextEdit's: Command-B, I, U; {, | and } align; R the ruler; + and - the size */
		switch (k) {
		case GDK_KEY_b: rich_command(d->rich, "bold"); return TRUE;
		case GDK_KEY_i: rich_command(d->rich, "italic"); return TRUE;
		case GDK_KEY_u: rich_command(d->rich, "underline"); return TRUE;
		case GDK_KEY_bracketleft: if (shift) { rich_command(d->rich, "left"); return TRUE; } break;
		case GDK_KEY_backslash: if (shift) { rich_command(d->rich, "centre"); return TRUE; } break;
		case GDK_KEY_bracketright: if (shift) { rich_command(d->rich, "right"); return TRUE; } break;
		case GDK_KEY_r: if (!shift) { cmd_ruler(d); return TRUE; } break;
		default: break;
		}
	}
	switch (k) {
	case GDK_KEY_t:
		if (shift)
			cmd_rich(d);
		else
			cmd_font(d);
		break;
	case GDK_KEY_n: cmd_new(d); break;
	case GDK_KEY_o: cmd_open(d); break;
	case GDK_KEY_s: shift ? cmd_save_as(d) : cmd_save(d); break;
	case GDK_KEY_w: cmd_close(d); break;
	case GDK_KEY_q: cmd_quit(d); break;
	case GDK_KEY_z:
		if (in_field)
			return FALSE;
		shift ? cmd_redo(d) : cmd_undo(d);
		break;
	case GDK_KEY_y:
		if (in_field || shift)
			return FALSE;
		cmd_redo(d);
		break;
	case GDK_KEY_f: cmd_find(d); break;
	case GDK_KEY_g: find_next(d, shift); break;
	case GDK_KEY_e: use_selection(d); break;
	case GDK_KEY_l: cmd_goto(d); break;
	case GDK_KEY_equal:
	case GDK_KEY_plus: cmd_bigger(d); break;
	case GDK_KEY_minus: cmd_smaller(d); break;
	case GDK_KEY_0: cmd_actual(d); break;
	/* Control's own: GTK's. Command's: the same, here. */
	case GDK_KEY_x:
	case GDK_KEY_c:
	case GDK_KEY_v:
	case GDK_KEY_a:
		if (!cmd || ctrl || shift)
			return FALSE;
		if (k == GDK_KEY_x)
			cmd_cut(d);
		else if (k == GDK_KEY_c)
			cmd_copy(d);
		else if (k == GDK_KEY_v)
			cmd_paste(d);
		else
			cmd_select_all(d);
		break;
	default:
		return FALSE;
	}
	return TRUE;
}

/* ---- Windows ---- */

static void doc_free(gpointer data, GObject *gone)
{
	(void)gone;
	Doc *d = data;
	if (d->lang_id)
		g_source_remove(d->lang_id);
	if (d->feed_id)
		g_source_remove(d->feed_id);
	if (d->pending)
		d->pending->d = NULL;
	rich_free(d->rich, FALSE);
	g_free(d->feed);
	g_clear_object(&d->search);
	g_clear_object(&d->buf);
	g_free(d->path);
	g_free(d->name);
	g_free(d);
}

static gboolean on_first_draw(GtkWidget *w, cairo_t *cr, gpointer data)
{
	(void)cr; (void)data;
	g_signal_handlers_disconnect_by_func(w, on_first_draw, data);
	if (g_getenv("G4_TEXT_TIMING"))
		g_printerr("g4-text: first window drawn %d ms after starting\n",
			   (int)((g_get_monotonic_time() - text_started) / 1000));
	return FALSE;
}

static Doc *doc_new(void)
{
	Doc *d = g_new0(Doc, 1);
	d->fmt.enc = ENC_UTF8;
	d->fmt.eol = EOL_LF;
	d->name = untitled_name();
	GtkWidget *win = gtk_application_window_new(text_app);
	d->win = GTK_WINDOW(win);
	g_object_set_data(G_OBJECT(win), "text-doc", d);
	g_object_weak_ref(G_OBJECT(win), doc_free, d);
	g_action_map_add_action_entries(G_ACTION_MAP(win), doc_actions, G_N_ELEMENTS(doc_actions), d);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "g4text");
	gtk_window_set_default_size(d->win, settings.width, settings.height);
	g4_glass_attach(d->win, NULL);    /* (no sidebar: its menus) */

	d->buf = gtk_source_buffer_new(NULL);
	if (scheme)
		gtk_source_buffer_set_style_scheme(d->buf, scheme);
	gtk_source_buffer_set_highlight_matching_brackets(d->buf, FALSE);
	d->view = GTK_SOURCE_VIEW(gtk_source_view_new_with_buffer(d->buf));
	GtkTextView *tv = GTK_TEXT_VIEW(d->view);
	gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(d->view)), "g4text-view");
	/* Room at the sides, and above the first line as a border that stays put. Not
	 * set_top_margin: with it GTK 3 lays out every line of a long file on the first
	 * draw (seconds on a G4), as it measures the screen without the margin. */
	gtk_text_view_set_left_margin(tv, 10);
	gtk_text_view_set_right_margin(tv, 10);
	gtk_text_view_set_border_window_size(tv, GTK_TEXT_WINDOW_TOP, 6);
	gtk_text_view_set_pixels_below_lines(tv, 1);
	gtk_source_view_set_auto_indent(d->view, TRUE);
	gtk_source_view_set_smart_home_end(d->view, GTK_SOURCE_SMART_HOME_END_BEFORE);
	d->search = gtk_source_search_context_new(d->buf, NULL);
	gtk_source_search_context_set_highlight(d->search, FALSE);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	d->ruler = TRUE;
	d->top = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(box), d->top, FALSE, FALSE, 0);
	d->find = find_bar(d);
	gtk_box_pack_start(GTK_BOX(box), d->find, FALSE, FALSE, 0);

	d->info = gtk_info_bar_new_with_buttons("_Reload", 1, "_Keep Mine", 2, NULL);
	gtk_info_bar_set_message_type(GTK_INFO_BAR(d->info), GTK_MESSAGE_INFO);
	d->info_label = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(d->info_label), 0);
	gtk_container_add(GTK_CONTAINER(gtk_info_bar_get_content_area(GTK_INFO_BAR(d->info))), d->info_label);
	g_signal_connect(d->info, "response", G_CALLBACK(on_info), d);
	gtk_widget_show_all(d->info);
	gtk_widget_set_no_show_all(d->info, TRUE);
	gtk_widget_hide(d->info);
	gtk_box_pack_start(GTK_BOX(box), d->info, FALSE, FALSE, 0);

	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_container_add(GTK_CONTAINER(sw), GTK_WIDGET(d->view));
	gtk_box_pack_start(GTK_BOX(box), sw, TRUE, TRUE, 0);

	GtkWidget *status = d->status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(status), "status");
	gtk_style_context_add_class(gtk_widget_get_style_context(status), "g4-bottombar");
	d->status_left = gtk_label_new("");
	d->status_right = gtk_label_new("");
	gtk_label_set_ellipsize(GTK_LABEL(d->status_left), PANGO_ELLIPSIZE_END);
	gtk_label_set_xalign(GTK_LABEL(d->status_left), 0);
	gtk_box_pack_start(GTK_BOX(status), d->status_left, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(status), d->status_right, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(box), status, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(win), box);

	g_signal_connect(d->buf, "mark-set", G_CALLBACK(on_mark_set), d);
	g_signal_connect(d->buf, "changed", G_CALLBACK(on_changed), d);
	g_signal_connect(d->buf, "modified-changed", G_CALLBACK(on_modified), d);
	g_signal_connect(d->buf, "notify::can-undo", G_CALLBACK(on_can_undo), d);
	g_signal_connect(d->buf, "notify::can-redo", G_CALLBACK(on_can_undo), d);
	g_signal_connect(d->search, "notify::occurrences-count", G_CALLBACK(on_count), d);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), d);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete), d);
	g_signal_connect(win, "notify::is-active", G_CALLBACK(on_active), d);
	g_signal_connect_after(win, "realize", G_CALLBACK(on_realize), d);
	static gboolean first = TRUE;
	if (first)
		g_signal_connect(win, "draw", G_CALLBACK(on_first_draw), NULL);
	first = FALSE;

	gtk_widget_show_all(box);
	doc_apply(d);
	on_can_undo(NULL, NULL, d);
	gtk_widget_grab_focus(GTK_WIDGET(d->view));
	return d;
}

/* A new window steps down and right from the front one, as on the Mac, back to the
 * top left when it would run off the screen. */
static void cascade(Doc *d)
{
	GList *docs = all_docs();
	Doc *front = NULL;
	for (GList *l = docs; l && !front; l = l->next)
		if (l->data != d && gtk_widget_get_visible(GTK_WIDGET(((Doc *)l->data)->win)))
			front = l->data;
	g_list_free(docs);
	GdkWindow *gw = front ? gtk_widget_get_window(GTK_WIDGET(front->win)) : NULL;
	if (!gw)
		return;
	GdkRectangle wa;
	gdk_monitor_get_workarea(gdk_display_get_monitor_at_window(gdk_window_get_display(gw), gw), &wa);
	int x, y, w, h;
	gtk_window_get_position(front->win, &x, &y);
	gtk_window_get_default_size(d->win, &w, &h);
	x += 24;
	y += 24;
	if (x + w > wa.x + wa.width || y + h > wa.y + wa.height) {
		x = wa.x + 40;
		y = wa.y + 30;
	}
	gtk_window_move(d->win, x, y);
}

static void doc_show(Doc *d)
{
	if (!gtk_widget_get_visible(GTK_WIDGET(d->win)))
		cascade(d);
	doc_title(d);
	doc_status(d);
	d->last_line = -1;
	doc_position(d);
	gtk_window_present(d->win);
	if (d->loading)
		loading(d, TRUE);       /* the busy pointer, now there's a window for it */
}

void text_new_window(void)
{
	Doc *d = doc_new();
	if (settings.rich)
		rich_on(d);
	doc_show(d);
	kind_menu(d);
}

static void cmd_open(Doc *d)
{
	GtkWidget *dlg = gtk_file_chooser_dialog_new("Open", d ? d->win : NULL, GTK_FILE_CHOOSER_ACTION_OPEN,
						     "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
	GtkFileChooser *fc = GTK_FILE_CHOOSER(dlg);
	g_signal_connect(dlg, "map-event", G_CALLBACK(fit_screen), NULL);
	gtk_file_chooser_set_select_multiple(fc, TRUE);
	gtk_file_chooser_set_local_only(fc, TRUE);
	gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
	g_autofree char *dir = d && d->path ? g_path_get_dirname(d->path) : last_dir ? g_strdup(last_dir) : documents_dir();
	gtk_file_chooser_set_current_folder(fc, dir);
	GSList *files = NULL;
	if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT)
		files = gtk_file_chooser_get_files(fc);
	gtk_widget_destroy(dlg);
	for (GSList *l = files; l; l = l->next)
		text_open(l->data);
	g_slist_free_full(files, g_object_unref);
}

/* Open a file: in its window if it's open already; in the front window if that's a new
 * one nothing has been typed in; else in a window of its own. A file that doesn't
 * exist yet is a new document by that name. */
void text_open(GFile *file)
{
	g_autofree char *path = g_file_get_path(file);
	Doc *front = front_doc();
	if (!path) {
		g_autofree char *uri = g_file_get_uri(file);
		tell(front ? front->win : NULL, "Text opens files on this computer only.", uri);
		return;
	}
	GList *docs = all_docs();
	for (GList *l = docs; l; l = l->next) {
		Doc *d = l->data;
		if (d->path && !strcmp(d->path, path)) {
			g_list_free(docs);
			gtk_window_present(d->win);
			return;
		}
	}
	g_list_free(docs);

	if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
		g_autofree char *name = g_filename_display_basename(path);
		g_autofree char *what = g_strdup_printf("“%s” is a folder.", name);
		tell(front ? front->win : NULL, what, "Text opens files: choose one in the folder.");
		return;
	}
	Doc *d = untouched(front) ? front : NULL;
	gboolean fresh = d == NULL;
	if (fresh)
		d = doc_new();
	if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
		set_path(d, path);
		d->exists = FALSE;
		doc_apply(d);
		language_later(d);
	} else if (!doc_open(d, path, ENC_AUTO, 0, fresh, front ? front->win : NULL)) {
		if (fresh)
			gtk_widget_destroy(GTK_WIDGET(d->win));
		return;
	} else {
		add_recent(path);
	}
	doc_show(d);
}

/* ---- G4_TEXT_TEST: commands, one every second and a half, on the front window
 * (for testing where nothing can press the keys): type=TEXT, find=TEXT, with=TEXT
 * (the replacement), replace, all, next, prev, done, save, saveas=PATH, close,
 * quit, answer=save|discard|cancel, mono, wrap, numbers, colours, bigger, smaller,
 * actual, goto=N, end, undo, redo, crlf, latin1, open=PATH, forget (Open Recent),
 * menu=N (open the Nth menu), nomenu, saveasdlg, opendlg. ---- */

static char **test_steps;
static int test_at;

static gboolean later_close(gpointer d) { cmd_close(d); return G_SOURCE_REMOVE; }
static gboolean later_quit(gpointer d) { cmd_quit(d); return G_SOURCE_REMOVE; }
static gboolean later_save(gpointer d) { cmd_save(d); return G_SOURCE_REMOVE; }
static gboolean later_save_as(gpointer d) { cmd_save_as(d); return G_SOURCE_REMOVE; }
static gboolean later_open_dialog(gpointer d) { cmd_open(d); return G_SOURCE_REMOVE; }

static gboolean later_open(gpointer path)
{
	g_autoptr(GFile) f = g_file_new_for_path(path);
	g_free(path);
	text_open(f);
	return G_SOURCE_REMOVE;
}

static gboolean cmd_rich_later(gpointer d) { cmd_rich(d); return G_SOURCE_REMOVE; }

static void toggle(Doc *d, const char *name) { g_action_group_activate_action(G_ACTION_GROUP(d->win), name, NULL); }

static void answer(const char *how)
{
	int r = !strcmp(how, "save") ? GTK_RESPONSE_ACCEPT : !strcmp(how, "discard") ? GTK_RESPONSE_REJECT : GTK_RESPONSE_CANCEL;
	GList *tops = gtk_window_list_toplevels();
	for (GList *l = tops; l; l = l->next)
		if (GTK_IS_DIALOG(l->data) && gtk_widget_get_visible(l->data))
			gtk_dialog_response(GTK_DIALOG(l->data), r);
	g_list_free(tops);
}

static gboolean test_step(gpointer data)
{
	(void)data;
	Doc *d = front_doc();
	const char *s = test_steps ? test_steps[test_at] : NULL;
	if (!s) {
		g_strfreev(test_steps);
		test_steps = NULL;
		return G_SOURCE_REMOVE;
	}
	test_at++;
	g_printerr("g4-text: test: %s\n", s);
	if (g_str_has_prefix(s, "answer=")) {
		answer(s + 7);
		return G_SOURCE_CONTINUE;
	}
	if (g_str_has_prefix(s, "open=")) {
		g_idle_add(later_open, g_strdup(s + 5));
		return G_SOURCE_CONTINUE;
	}
	if (!d)
		return G_SOURCE_CONTINUE;
	if (g_str_has_prefix(s, "type=")) {
		g_autofree char *t = g_strcompress(s + 5);
		gtk_text_buffer_insert_interactive_at_cursor(tb(d), t, -1, TRUE);
	} else if (g_str_has_prefix(s, "find=")) {
		find_show(d, FALSE);
		gtk_entry_set_text(GTK_ENTRY(d->find_entry), s + 5);
		find_run(d, FALSE, TRUE);
	} else if (g_str_has_prefix(s, "with=")) {
		find_show(d, TRUE);
		gtk_entry_set_text(GTK_ENTRY(d->replace_entry), s + 5);
	} else if (!strcmp(s, "replace"))
		replace_one(d);
	else if (!strcmp(s, "all"))
		replace_all(d);
	else if (!strcmp(s, "next"))
		find_next(d, FALSE);
	else if (!strcmp(s, "prev"))
		find_next(d, TRUE);
	else if (!strcmp(s, "done"))
		find_hide(d);
	else if (!strcmp(s, "save"))
		g_idle_add(later_save, d);
	else if (g_str_has_prefix(s, "saveas=")) {
		set_path(d, s + 7);
		g_idle_add(later_save, d);
	} else if (!strcmp(s, "close"))
		g_idle_add(later_close, d);
	else if (!strcmp(s, "quit"))
		g_idle_add(later_quit, d);
	else if (!strcmp(s, "mono"))
		toggle(d, "mono");
	else if (!strcmp(s, "wrap"))
		toggle(d, "wrap");
	else if (!strcmp(s, "numbers"))
		toggle(d, "numbers");
	else if (!strcmp(s, "colours"))
		toggle(d, "colours");
	else if (!strcmp(s, "bigger"))
		zoom(1);
	else if (!strcmp(s, "smaller"))
		zoom(-1);
	else if (!strcmp(s, "actual"))
		zoom(0);
	else if (g_str_has_prefix(s, "goto="))
		go_to_line(d, atoi(s + 5));
	else if (!strcmp(s, "end"))
		g_signal_emit_by_name(d->view, "move-cursor", GTK_MOVEMENT_BUFFER_ENDS, 1, FALSE);
	else if (!strcmp(s, "undo"))
		cmd_undo(d);
	else if (!strcmp(s, "redo"))
		cmd_redo(d);
	else if (!strcmp(s, "crlf"))
		g_action_group_activate_action(G_ACTION_GROUP(d->win), "eol", g_variant_new_int32(EOL_CRLF));
	else if (g_str_has_prefix(s, "menu=")) {
		GtkWidget *bar = g4_menu_bar_in(d->win);
		GList *tops = bar ? gtk_container_get_children(GTK_CONTAINER(bar)) : NULL;
		GtkWidget *top = g_list_nth_data(tops, (guint)atoi(s + 5));
		if (top)
			gtk_menu_shell_select_item(GTK_MENU_SHELL(bar), top);
		g_list_free(tops);
	} else if (!strcmp(s, "nomenu")) {
		if (g4_menu_bar_in(d->win))
			gtk_menu_shell_deactivate(GTK_MENU_SHELL(g4_menu_bar_in(d->win)));
	}
	else if (!strcmp(s, "saveasdlg"))
		g_idle_add(later_save_as, d);
	else if (!strcmp(s, "opendlg"))
		g_idle_add(later_open_dialog, d);
	else if (!strcmp(s, "forget"))
		on_clear_recent();
	else if (!strcmp(s, "rich") || !strcmp(s, "plain"))
		g_idle_add(cmd_rich_later, d);
	else if (d->rich && (!strcmp(s, "bold") || !strcmp(s, "italic") || !strcmp(s, "underline") || !strcmp(s, "left") ||
			     !strcmp(s, "centre") || !strcmp(s, "right") || !strcmp(s, "justify") || !strcmp(s, "fontbigger") ||
			     !strcmp(s, "fontsmaller") || !strcmp(s, "bullets") || !strcmp(s, "numbers")))
		rich_command(d->rich, !strcmp(s, "fontbigger") ? "bigger" : !strcmp(s, "fontsmaller") ? "smaller" : s);
	else if (!strcmp(s, "ruler"))
		cmd_ruler(d);
	else if (!strcmp(s, "selectall"))
		cmd_select_all(d);
	else if (g_str_has_prefix(s, "line=")) {
		/* line=N: select the Nth line (from 1), its newline not included */
		GtkTextIter a, z;
		gtk_text_buffer_get_iter_at_line(tb(d), &a, atoi(s + 5) - 1);
		z = a;
		if (!gtk_text_iter_ends_line(&z))
			gtk_text_iter_forward_to_line_end(&z);
		gtk_text_buffer_select_range(tb(d), &z, &a);
	} else if (g_str_has_prefix(s, "font=") && d->rich) {
		g_auto(GStrv) f = g_strsplit(s + 5, ":", 2);
		rich_set_font(d->rich, f[0], f[1] ? g_ascii_strtod(f[1], NULL) : 0);
	} else if (!strcmp(s, "latin1"))
		g_action_group_activate_action(G_ACTION_GROUP(d->win), "enc", g_variant_new_int32(ENC_WIN_LATIN1));
	return G_SOURCE_CONTINUE;
}

/* ---- Starting ---- */

/* (in the theme's colours, g4_*: Light and Dark both) */
static const char base_css[] =
	".g4text menubar { padding: 0; box-shadow: none; border-bottom: 1px solid @g4_separator; }\n"
	".g4text menubar > menuitem { padding: 2px 9px; }\n"
	".g4text .find-bar { padding: 5px 8px; background-color: @g4_window; border-bottom: 1px solid @g4_toolbar_line; }\n"
	".g4text .find-bar entry.error { color: @g4_destructive; }\n"
	".g4text .find-count { color: @g4_text_secondary; }\n"
	".g4text .status { padding: 2px 10px 3px; }\n"
	/* the ruler, under the format bar */
	".g4text .ruler { background-color: @g4_toolbar; border-bottom: 1px solid @g4_toolbar_line; }\n"
	".g4text .bar-holder, .g4text .bar-holder viewport { background: none; border: none; box-shadow: none; }\n"
	".g4text .format-bar { padding: 0 8px; }\n"
	".g4text .format-bar button { padding: 0 6px; }\n"
	".g4text .format-bar combobox button.combo { padding: 0 4px 0 8px; }\n"
	".g4text .format-bar combobox entry { min-height: 20px; padding: 0 4px; border-radius: 5px 0 0 5px; font-size: 13px; }\n";

/* Is the desktop dark now? (The theme's window colour, darker than half grey.) */
static gboolean desktop_dark(void)
{
	GtkWidgetPath *path = gtk_widget_path_new();
	gtk_widget_path_append_type(path, GTK_TYPE_WINDOW);
	GtkStyleContext *sc = gtk_style_context_new();
	gtk_style_context_set_path(sc, path);
	gtk_style_context_set_screen(sc, gdk_screen_get_default());
	GdkRGBA c;
	gboolean dark = gtk_style_context_lookup_color(sc, "theme_bg_color", &c) && 0.299 * c.red + 0.587 * c.green + 0.114 * c.blue < 0.5;
	g_object_unref(sc);
	gtk_widget_path_unref(path);
	return dark;
}

/* The code's colours to suit: g4linux in Light, g4linux-dark in Dark. */
static void choose_scheme(void)
{
	GtkSourceStyleSchemeManager *sm = gtk_source_style_scheme_manager_get_default();
	gboolean dark = desktop_dark();
	GtkSourceStyleScheme *s = gtk_source_style_scheme_manager_get_scheme(sm, dark ? "g4linux-dark" : "g4linux");
	if (!s)
		s = gtk_source_style_scheme_manager_get_scheme(sm, dark ? "oblivion" : "classic");
	if (s == scheme)
		return;
	scheme = s;
	for (GList *w = gtk_application_get_windows(text_app); w; w = w->next) {
		Doc *d = g_object_get_data(G_OBJECT(w->data), "text-doc");
		if (d && scheme)
			gtk_source_buffer_set_style_scheme(d->buf, scheme);
	}
}

static gboolean scheme_later(gpointer u)
{
	(void)u;
	choose_scheme();
	return G_SOURCE_REMOVE;
}

static void on_theme_changed(GObject *o, GParamSpec *p, gpointer u)
{
	(void)o;
	(void)p;
	(void)u;
	/* (once GTK has read the new theme) */
	g_idle_add(scheme_later, NULL);
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win. */
static void g4_colour_fallback(void)
{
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

void text_startup(void)
{
	settings_load();
	gtk_source_init();
	/* WM_CLASS g4-text.Text: the menu bar calls it Text. */
	gdk_set_program_class("Text");
	gtk_window_set_default_icon_name("g4-editor");

	GtkSourceStyleSchemeManager *sm = gtk_source_style_scheme_manager_get_default();
	const char *data = g_getenv("G4_TEXT_DATA");    /* testing: the colours beside the program */
	if (data)
		gtk_source_style_scheme_manager_prepend_search_path(sm, data);
	choose_scheme();
	g_signal_connect(gtk_settings_get_default(), "notify::gtk-theme-name", G_CALLBACK(on_theme_changed), NULL);
	g_signal_connect(gtk_settings_get_default(), "notify::gtk-color-scheme", G_CALLBACK(on_theme_changed), NULL);   /* (a switch, by libg4-appearance) */

	menus_install();
	g_timeout_add_full(G_PRIORITY_LOW, 1500, fill_recent_later, NULL, NULL);
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, base_css, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
	font_css = gtk_css_provider_new();
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(font_css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
	font_css_update();

	const char *test = g_getenv("G4_TEXT_TEST");
	if (test && *test) {
		test_steps = g_strsplit(test, ",", -1);
		g_timeout_add(1500, test_step, NULL);
	}
}
