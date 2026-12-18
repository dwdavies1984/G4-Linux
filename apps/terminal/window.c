/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Terminal's windows and tabs. */
#include "terminal.h"

#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#ifndef PCRE2_CASELESS
#define PCRE2_CASELESS 0x00000008u
#endif
#ifndef PCRE2_MULTILINE
#define PCRE2_MULTILINE 0x00000400u
#endif

#define SCROLLBACK 10000
#define MIN_POINTS 6
#define MAX_POINTS 36
#define MAX_PROFILES 8

typedef struct Win Win;

typedef struct {
	Win *w;
	GtkWidget *page, *label;
	VteTerminal *vt;
	GPid pid;
	gint64 started;
	gboolean hold, exited;
	char *title;                    /* --title */
	char *family;                   /* --font's, or NULL for Preferences' */
	char *proc;                     /* the program in front, last seen */
	char *cmd;                      /* the command's name, for when it has ended */
	const Profile *profile;
	gboolean own_profile, own_size;
	int size;                       /* points */
	gboolean flashing;
	guint flash_id, refresh_id, close_id;
	GtkWidget *menu, *m_open, *m_copy_link, *m_link_sep, *m_copy;
	GtkWidget *m_profile[MAX_PROFILES];
	char *menu_url;
	gboolean menu_sync;
} Tab;

struct Win {
	GtkWindow *win;
	GtkNotebook *nb;
	GtkWidget *find, *find_entry;
	char *find_text;
	char **env;                     /* its new tabs': the environment it was opened with */
	gboolean rgba, confirmed, dying;
	int fit_cols, fit_rows;         /* to resize to, in characters, once laid out */
	gboolean fit_armed;
	int hint_bw, hint_bh, hint_cw, hint_ch;
	guint layout_id, poll_id;
	char *shown;                    /* the title on show */
};

static VteRegex *url_regex;

static void tab_refresh(Tab *t);
static void tab_close(Tab *t, gboolean ask);
static void win_close(Win *w, gboolean ask);
static void win_title(Win *w);
static Tab *tab_new(Win *w, const Spec *s, const char *cwd, char **env, Tab *from);
static Win *win_new(const Spec *s, char **env);

/* ---- Finding things ---- */

static Tab *page_tab(GtkWidget *page)
{
	return page ? g_object_get_data(G_OBJECT(page), "term-tab") : NULL;
}

static Tab *cur_tab(Win *w)
{
	int n = gtk_notebook_get_current_page(w->nb);
	return n < 0 ? NULL : page_tab(gtk_notebook_get_nth_page(w->nb, n));
}

static Win *win_of(GtkWindow *win)
{
	return win ? g_object_get_data(G_OBJECT(win), "term-win") : NULL;
}

/* Terminal's windows, the one used last first. */
static GList *all_wins(void)
{
	GList *out = NULL;
	for (GList *l = gtk_application_get_windows(term_app); l; l = l->next)
		if (win_of(l->data))
			out = g_list_append(out, win_of(l->data));
	return out;
}

static GList *win_tabs(Win *w)
{
	GList *out = NULL;
	int n = gtk_notebook_get_n_pages(w->nb);
	for (int i = 0; i < n; i++)
		out = g_list_append(out, page_tab(gtk_notebook_get_nth_page(w->nb, i)));
	return out;
}

gboolean term_has_windows(void)
{
	return gtk_application_get_windows(term_app) != NULL;
}

/* ---- Processes ---- */

/* The process group in front on the tab's terminal: the shell, or what it runs. */
static pid_t fg_pgrp(Tab *t)
{
	if (t->exited || t->pid <= 0)
		return -1;
	VtePty *pty = vte_terminal_get_pty(t->vt);
	int fd = pty ? vte_pty_get_fd(pty) : -1;
	return fd < 0 ? -1 : tcgetpgrp(fd);
}

static char *proc_name(pid_t pid)
{
	char path[64], *s = NULL;
	g_snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
	if (!g_file_get_contents(path, &s, NULL, NULL))
		return NULL;
	return g_strchomp(s);
}

static gboolean is_shell(const char *name)
{
	static const char *const shells[] = {"bash", "sh", "dash", "zsh", "fish", "ksh", "mksh", "tcsh",
					     "csh", "login", "tmux", "screen", NULL};
	return name && g_strv_contains(shells, name);
}

/* Programs nothing is lost by closing on. */
static gboolean is_harmless(const char *name)
{
	static const char *const viewers[] = {"top", "htop", "btop", "alsamixer", "less", "more", "man",
					      "watch", "fastfetch", "cmatrix", NULL};
	return name && g_strv_contains(viewers, name);
}

/* What would be stopped by closing the tab: the program's name, or NULL. As on the
 * Mac: anything in front but a shell (an installer's sudo, an editor, a chat). */
static char *tab_busy(Tab *t)
{
	pid_t pg = fg_pgrp(t);
	if (pg <= 0)
		return NULL;
	char *name = proc_name(pg);
	if (!name || is_shell(name) || is_harmless(name)) {
		g_free(name);
		return NULL;
	}
	return name;
}

static void add_busy(GString *s, Tab *t)
{
	g_autofree char *b = tab_busy(t);
	if (b)
		g_string_append_printf(s, "%s%s", s->len ? ", " : "", b);
}

static char *win_busy(Win *w)
{
	GString *s = g_string_new(NULL);
	GList *tabs = win_tabs(w);
	for (GList *l = tabs; l; l = l->next)
		add_busy(s, l->data);
	g_list_free(tabs);
	if (s->len)
		return g_string_free(s, FALSE);
	g_string_free(s, TRUE);
	return NULL;
}

/* The working directory of the tab's shell, for a new tab beside it. */
static char *tab_cwd(Tab *t)
{
	if (!t || t->exited || t->pid <= 0)
		return NULL;
	char path[64];
	g_snprintf(path, sizeof path, "/proc/%d/cwd", (int)t->pid);
	return g_file_read_link(path, NULL);
}

/* ---- Looks ---- */

static void tab_apply_profile(Tab *t)
{
	const Profile *p = t->profile;
	GdkRGBA bg = p->bg;
	if (t->w->rgba)
		bg.alpha = p->opacity;
	vte_terminal_set_colors(t->vt, &p->fg, &bg, p->palette, 16);
	vte_terminal_set_color_bold(t->vt, p->bold.alpha > 0 ? &p->bold : NULL);
	vte_terminal_set_color_cursor(t->vt, &p->cursor);
	vte_terminal_set_color_cursor_foreground(t->vt, &p->cursor_text);
	vte_terminal_set_color_highlight(t->vt, &p->sel);
	vte_terminal_set_color_highlight_foreground(t->vt, NULL);

	GtkStyleContext *sc = gtk_widget_get_style_context(t->page);
	for (int i = 0; i < profile_count(); i++) {
		g_autofree char *low = g_ascii_strdown(profile_nth(i)->name, -1);
		g_autofree char *cls = g_strconcat("profile-", low, NULL);
		if (profile_nth(i) == p)
			gtk_style_context_add_class(sc, cls);
		else
			gtk_style_context_remove_class(sc, cls);
	}
}

static void tab_apply_font(Tab *t)
{
	PangoFontDescription *d = pango_font_description_from_string(t->family ? t->family : settings.font);
	pango_font_description_set_size(d, t->size * PANGO_SCALE);
	vte_terminal_set_font(t->vt, d);
	pango_font_description_free(d);
}

/* ---- Size: whole characters, as the Mac's Terminal ---- */

/* Keep the window at this tab's size in characters through the change about to be
 * made (a bigger font, the tab bar coming or going). */
static void win_hold_size(Win *w, Tab *t)
{
	if (!t || !gtk_widget_get_realized(GTK_WIDGET(w->win)))
		return;
	w->fit_cols = vte_terminal_get_column_count(t->vt);
	w->fit_rows = vte_terminal_get_row_count(t->vt);
	w->fit_armed = FALSE;
}

/* After layout: the window resizes in steps of a character (the window manager shows
 * its size as columns and rows), and to its size held above. */
static gboolean win_layout(gpointer data)
{
	Win *w = data;
	w->layout_id = 0;
	Tab *t = cur_tab(w);
	GtkWidget *vw = t ? GTK_WIDGET(t->vt) : NULL;
	if (w->dying || !vw || !gtk_widget_get_realized(vw))
		return G_SOURCE_REMOVE;

	GtkStyleContext *sc = gtk_widget_get_style_context(vw);
	GtkBorder pad;
	gtk_style_context_get_padding(sc, gtk_style_context_get_state(sc), &pad);
	int cw = vte_terminal_get_char_width(t->vt), ch = vte_terminal_get_char_height(t->vt);
	int bw = gtk_widget_get_allocated_width(GTK_WIDGET(w->win)) - gtk_widget_get_allocated_width(vw) + pad.left + pad.right;
	int bh = gtk_widget_get_allocated_height(GTK_WIDGET(w->win)) - gtk_widget_get_allocated_height(vw) + pad.top + pad.bottom;
	if (cw > 0 && ch > 0 && (bw != w->hint_bw || bh != w->hint_bh || cw != w->hint_cw || ch != w->hint_ch)) {
		GdkGeometry g = {0};
		g.base_width = bw;
		g.base_height = bh;
		g.width_inc = cw;
		g.height_inc = ch;
		g.min_width = bw + cw * 20;
		g.min_height = bh + ch * 4;
		gtk_window_set_geometry_hints(w->win, NULL, &g,
					      GDK_HINT_RESIZE_INC | GDK_HINT_MIN_SIZE | GDK_HINT_BASE_SIZE);
		w->hint_bw = bw;
		w->hint_bh = bh;
		w->hint_cw = cw;
		w->hint_ch = ch;
	}
	if (w->fit_cols > 0 && w->fit_armed) {
		GdkWindow *gw = gtk_widget_get_window(GTK_WIDGET(w->win));
		GdkWindowState st = gw ? gdk_window_get_state(gw) : 0;
		if (!(st & (GDK_WINDOW_STATE_MAXIMIZED | GDK_WINDOW_STATE_FULLSCREEN | GDK_WINDOW_STATE_TILED)))
			gtk_window_resize(w->win, bw + w->fit_cols * cw, bh + w->fit_rows * ch);
		w->fit_cols = w->fit_rows = 0;
		w->fit_armed = FALSE;
	}
	win_title(w);
	return G_SOURCE_REMOVE;
}

static void win_queue_layout(Win *w)
{
	if (!w->layout_id && !w->dying)
		w->layout_id = g_idle_add(win_layout, w);
}

static void on_vt_allocate(GtkWidget *vt, GdkRectangle *a, Tab *t)
{
	(void)vt; (void)a;
	if (t != cur_tab(t->w))
		return;
	if (t->w->fit_cols)
		t->w->fit_armed = TRUE;
	win_queue_layout(t->w);
}

static void tabs_visible(Win *w)
{
	gboolean show = gtk_notebook_get_n_pages(w->nb) > 1;
	if (show == gtk_notebook_get_show_tabs(w->nb))
		return;
	win_hold_size(w, cur_tab(w));
	gtk_notebook_set_show_tabs(w->nb, show);
}

static void win_zoom(Win *w, int step)   /* 0: back to the usual size */
{
	Tab *c = cur_tab(w);
	if (!c)
		return;
	int size = step ? CLAMP(c->size + step, MIN_POINTS, MAX_POINTS) : settings.font_size;
	if (size == c->size)
		return;
	win_hold_size(w, c);
	GList *tabs = win_tabs(w);
	for (GList *l = tabs; l; l = l->next) {
		Tab *t = l->data;
		t->size = size;
		t->own_size = step != 0;
		tab_apply_font(t);
	}
	g_list_free(tabs);
}

/* ---- Titles: "dylan — bash — 80×24" ---- */

static void win_title(Win *w)
{
	Tab *t = cur_tab(w);
	if (!t || w->dying)
		return;
	g_autofree char *osc = vte_terminal_dup_termprop_string(t->vt, VTE_TERMPROP_XTERM_TITLE, NULL);
	if (osc && !*osc)
		g_clear_pointer(&osc, g_free);
	GString *s = g_string_new(t->title ? t->title : osc ? osc : g_get_user_name());
	if (t->title && osc && strcmp(osc, t->title))
		g_string_append_printf(s, " — %s", osc);
	if (t->proc && !t->exited)
		g_string_append_printf(s, " — %s", t->proc);
	g_string_append_printf(s, " — %ld×%ld", vte_terminal_get_column_count(t->vt),
			       vte_terminal_get_row_count(t->vt));
	if (g_strcmp0(s->str, w->shown)) {
		gtk_window_set_title(w->win, s->str);
		g_free(w->shown);
		w->shown = g_string_free(s, FALSE);
	} else {
		g_string_free(s, TRUE);
	}
}

/* What's running, for the tab's label and the window's title. */
static void tab_refresh(Tab *t)
{
	if (t->w->dying)
		return;
	pid_t pg = fg_pgrp(t);
	char *proc = pg > 0 ? proc_name(pg) : NULL;
	if (proc || t->exited) {
		g_free(t->proc);
		t->proc = proc;
	}
	g_autofree char *osc = vte_terminal_dup_termprop_string(t->vt, VTE_TERMPROP_XTERM_TITLE, NULL);
	if (osc && !*osc)
		g_clear_pointer(&osc, g_free);
	/* The tab says what's running; at the prompt, the title. */
	const char *label = t->proc && pg != t->pid && !is_shell(t->proc) ? t->proc
			  : t->title ? t->title : osc ? osc : t->proc ? t->proc : t->cmd ? t->cmd : "Terminal";
	if (strcmp(gtk_label_get_text(GTK_LABEL(t->label)), label))
		gtk_label_set_text(GTK_LABEL(t->label), label);
	if (t == cur_tab(t->w))
		win_title(t->w);
}

static gboolean refresh_later(gpointer data)
{
	Tab *t = data;
	t->refresh_id = 0;
	tab_refresh(t);
	return G_SOURCE_REMOVE;
}

/* Output: check what's in front a little later (not on every line). */
static void on_contents(VteTerminal *vt, Tab *t)
{
	(void)vt;
	if (!t->refresh_id)
		t->refresh_id = g_timeout_add(300, refresh_later, t);
}

static void on_title(VteTerminal *vt, const char *prop, Tab *t)
{
	(void)vt; (void)prop;
	tab_refresh(t);
}

/* While the window is in front, look once a second (a program that prints nothing). */
static gboolean win_poll(gpointer data)
{
	Win *w = data;
	Tab *t = cur_tab(w);
	if (t)
		tab_refresh(t);
	return G_SOURCE_CONTINUE;
}

static void on_active(GObject *o, GParamSpec *ps, Win *w)
{
	(void)o; (void)ps;
	gboolean active = gtk_window_is_active(w->win);
	if (active && !w->poll_id) {
		w->poll_id = g_timeout_add_seconds(1, win_poll, w);
		gtk_window_set_urgency_hint(w->win, FALSE);
		win_poll(w);
	} else if (!active && w->poll_id) {
		g_source_remove(w->poll_id);
		w->poll_id = 0;
	}
}

/* ---- The bell: a flash ---- */

static gboolean flash_off(gpointer data)
{
	Tab *t = data;
	t->flash_id = 0;
	t->flashing = FALSE;
	gtk_widget_queue_draw(GTK_WIDGET(t->vt));
	return G_SOURCE_REMOVE;
}

static void on_bell(VteTerminal *vt, Tab *t)
{
	(void)vt;
	t->flashing = TRUE;
	gtk_widget_queue_draw(GTK_WIDGET(t->vt));
	if (t->flash_id)
		g_source_remove(t->flash_id);
	t->flash_id = g_timeout_add(120, flash_off, t);
	if (!gtk_window_is_active(t->w->win))
		gtk_window_set_urgency_hint(t->w->win, TRUE);
}

static gboolean on_draw_after(GtkWidget *wd, cairo_t *cr, Tab *t)
{
	(void)wd;
	if (t->flashing) {
		const GdkRGBA *c = &t->profile->fg;
		cairo_set_source_rgba(cr, c->red, c->green, c->blue, .22);
		cairo_paint(cr);
	}
	return FALSE;
}

/* ---- Links ---- */

static char *link_at(Tab *t, GdkEvent *e)
{
	char *u = vte_terminal_hyperlink_check_event(t->vt, e);
	if (!u) {
		int tag;
		u = vte_terminal_match_check_event(t->vt, e, &tag);
	}
	if (u && !g_ascii_strncasecmp(u, "www.", 4)) {
		char *x = g_strconcat("http://", u, NULL);
		g_free(u);
		u = x;
	}
	return u;
}

/* With xdg-open (G4 Linux keeps it in /usr/sbin), or else GIO's choice. */
static void open_url(Tab *t, const char *url)
{
	g_autofree char *xdg = g_find_program_in_path("xdg-open");
	if (!xdg && g_file_test("/usr/sbin/xdg-open", G_FILE_TEST_IS_EXECUTABLE))
		xdg = g_strdup("/usr/sbin/xdg-open");
	g_autoptr(GError) err = NULL;
	if (xdg) {
		const char *argv[] = {xdg, url, NULL};
		if (g_spawn_async(NULL, (char **)argv, t->w->env,
				  G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, &err))
			return;
		g_clear_error(&err);
	}
	if (!g_app_info_launch_default_for_uri(url, NULL, &err))
		g_printerr("g4-terminal: can't open %s: %s\n", url, err->message);
}

/* Command-click (or Control-click) on a link opens it. */
static gboolean on_click(GtkWidget *wd, GdkEventButton *e, Tab *t)
{
	(void)wd;
	if (e->type != GDK_BUTTON_PRESS || e->button != 1 ||
	    !(e->state & (GDK_SUPER_MASK | GDK_MOD4_MASK | GDK_CONTROL_MASK)))
		return FALSE;
	g_autofree char *url = link_at(t, (GdkEvent *)e);
	if (!url)
		return FALSE;
	open_url(t, url);
	return TRUE;
}

/* ---- Dropping files: their paths, quoted as the Mac does ---- */

static char *quote_path(const char *p)
{
	if (strpbrk(p, "\n\t\r"))
		return g_shell_quote(p);
	GString *s = g_string_new(NULL);
	for (const char *c = p; *c; c++) {
		if (strchr(" !\"#$&'()*;<>?[\\]^`{|}", *c) || (*c == '~' && c == p))
			g_string_append_c(s, '\\');
		g_string_append_c(s, *c);
	}
	return g_string_free(s, FALSE);
}

static void on_drop(GtkWidget *wd, GdkDragContext *ctx, int x, int y, GtkSelectionData *data, guint info,
		    guint time, Tab *t)
{
	(void)wd; (void)ctx; (void)x; (void)y; (void)info; (void)time;
	GString *s = g_string_new(NULL);
	char **uris = gtk_selection_data_get_uris(data);
	if (uris && uris[0]) {
		for (int i = 0; uris[i]; i++) {
			g_autofree char *path = g_filename_from_uri(uris[i], NULL, NULL);
			g_autofree char *q = quote_path(path ? path : uris[i]);
			g_string_append(s, q);
			g_string_append_c(s, ' ');
		}
	} else {
		g_autofree guchar *text = gtk_selection_data_get_text(data);
		if (text)
			g_string_append(s, (const char *)text);
	}
	g_strfreev(uris);
	if (s->len)
		vte_terminal_paste_text(t->vt, s->str);
	g_string_free(s, TRUE);
	gtk_widget_grab_focus(GTK_WIDGET(t->vt));
}

/* ---- Commands ---- */

static void tab_copy(Tab *t)
{
	if (vte_terminal_get_has_selection(t->vt))
		vte_terminal_copy_clipboard_format(t->vt, VTE_FORMAT_TEXT);
}

/* Clear Scrollback (Command-K): the scrollback and the screen go, and the line being
 * typed on moves to the top, as on the Mac. In a program of its own (an editor) only
 * the scrollback goes. */
static void tab_clear(Tab *t)
{
	GString *s = g_string_new(NULL);
	pid_t pg = fg_pgrp(t);
	if (!t->exited && (pg <= 0 || pg == t->pid)) {
		glong col, row;
		vte_terminal_get_cursor_position(t->vt, &col, &row);
		GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(t->vt));
		long top = (long)gtk_adjustment_get_upper(adj) - vte_terminal_get_row_count(t->vt);
		long on = row - top;
		if (on > 0)
			g_string_append_printf(s, "\033[%ldS\033[%ldA", on, on);
	}
	g_string_append(s, "\033[3J");
	vte_terminal_feed(t->vt, s->str, (gssize)s->len);
	g_string_free(s, TRUE);
}

static void tab_set_profile(Tab *t, const Profile *p)
{
	t->profile = p;
	t->own_profile = TRUE;
	tab_apply_profile(t);
}

/* ---- The menu on the terminal (right-click) ---- */

static void m_open(GtkMenuItem *i, Tab *t) { (void)i; if (t->menu_url) open_url(t, t->menu_url); }
static void m_copy_link(GtkMenuItem *i, Tab *t)
{
	(void)i;
	if (t->menu_url)
		gtk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(t->vt), GDK_SELECTION_CLIPBOARD),
				       t->menu_url, -1);
}
static void m_copy(GtkMenuItem *i, Tab *t) { (void)i; tab_copy(t); }
static void m_paste(GtkMenuItem *i, Tab *t) { (void)i; vte_terminal_paste_clipboard(t->vt); }
static void m_select_all(GtkMenuItem *i, Tab *t) { (void)i; vte_terminal_select_all(t->vt); }
static void m_clear(GtkMenuItem *i, Tab *t) { (void)i; tab_clear(t); }
static void find_show(Win *w);
static void m_find(GtkMenuItem *i, Tab *t) { (void)i; find_show(t->w); }
static void m_new_tab(GtkMenuItem *i, Tab *t) { (void)i; tab_new(t->w, NULL, NULL, t->w->env, t); }
static void m_new_window(GtkMenuItem *i, Tab *t)
{
	(void)i;
	term_new_window(g_get_home_dir(), t->w->env);
}
static void m_prefs(GtkMenuItem *i, Tab *t) { (void)i; prefs_show(t->w->win); }
static void m_profile(GtkCheckMenuItem *i, Tab *t)
{
	if (t->menu_sync || !gtk_check_menu_item_get_active(i))
		return;
	tab_set_profile(t, g_object_get_data(G_OBJECT(i), "profile"));
}

static GtkWidget *menu_add(GtkWidget *menu, const char *label, GCallback cb, Tab *t)
{
	GtkWidget *i = label ? gtk_menu_item_new_with_mnemonic(label) : gtk_separator_menu_item_new();
	if (cb)
		g_signal_connect(i, "activate", cb, t);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	gtk_widget_show(i);
	return i;
}

static GtkWidget *tab_menu(Tab *t)
{
	GtkWidget *m = gtk_menu_new();
	t->m_open = menu_add(m, "_Open Link", G_CALLBACK(m_open), t);
	t->m_copy_link = menu_add(m, "Copy _Link", G_CALLBACK(m_copy_link), t);
	t->m_link_sep = menu_add(m, NULL, NULL, t);
	t->m_copy = menu_add(m, "_Copy", G_CALLBACK(m_copy), t);
	menu_add(m, "_Paste", G_CALLBACK(m_paste), t);
	menu_add(m, "Select _All", G_CALLBACK(m_select_all), t);
	menu_add(m, NULL, NULL, t);
	menu_add(m, "Clear Scroll_back", G_CALLBACK(m_clear), t);
	menu_add(m, "_Find…", G_CALLBACK(m_find), t);
	menu_add(m, NULL, NULL, t);
	menu_add(m, "New _Tab", G_CALLBACK(m_new_tab), t);
	menu_add(m, "New _Window", G_CALLBACK(m_new_window), t);
	menu_add(m, NULL, NULL, t);

	GtkWidget *sub = gtk_menu_new();
	GSList *group = NULL;
	for (int i = 0; i < profile_count() && i < MAX_PROFILES; i++) {
		GtkWidget *r = gtk_radio_menu_item_new_with_label(group, profile_nth(i)->name);
		group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(r));
		g_object_set_data(G_OBJECT(r), "profile", (gpointer)profile_nth(i));
		g_signal_connect(r, "toggled", G_CALLBACK(m_profile), t);
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), r);
		gtk_widget_show(r);
		t->m_profile[i] = r;
	}
	GtkWidget *pi = menu_add(m, "P_rofile", NULL, t);
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(pi), sub);
	menu_add(m, "Pr_eferences…", G_CALLBACK(m_prefs), t);
	return m;
}

static void on_setup_menu(VteTerminal *vt, VteEventContext const *ctx, Tab *t)
{
	if (!ctx)
		return;
	if (!t->menu) {
		t->menu = tab_menu(t);
		vte_terminal_set_context_menu(vt, t->menu);
	}
	g_clear_pointer(&t->menu_url, g_free);
	GdkEvent *e = vte_event_context_get_event(ctx);
	if (e)
		t->menu_url = link_at(t, e);
	gtk_widget_set_visible(t->m_open, t->menu_url != NULL);
	gtk_widget_set_visible(t->m_copy_link, t->menu_url != NULL);
	gtk_widget_set_visible(t->m_link_sep, t->menu_url != NULL);
	gtk_widget_set_sensitive(t->m_copy, vte_terminal_get_has_selection(vt));
	t->menu_sync = TRUE;
	for (int i = 0; i < profile_count() && i < MAX_PROFILES; i++)
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(t->m_profile[i]), profile_nth(i) == t->profile);
	t->menu_sync = FALSE;
}

/* ---- The shell, or the command ---- */

static char *user_shell(char **env)
{
	const char *sh = g_environ_getenv(env, "SHELL");
	if (sh && *sh && g_file_test(sh, G_FILE_TEST_IS_EXECUTABLE))
		return g_strdup(sh);
	struct passwd *pw = getpwuid(getuid());
	if (pw && pw->pw_shell && *pw->pw_shell)
		return g_strdup(pw->pw_shell);
	return g_strdup("/bin/sh");
}

static char **child_env(char **env)
{
	char **e = g_strdupv(env);
	static const char *const drop[] = {"DESKTOP_STARTUP_ID", "XDG_ACTIVATION_TOKEN", "COLUMNS", "LINES",
					   "WINDOWID", "GIO_LAUNCHED_DESKTOP_FILE", "GIO_LAUNCHED_DESKTOP_FILE_PID",
					   "VTE_VERSION", "TERM", "COLORTERM"};
	for (guint i = 0; i < G_N_ELEMENTS(drop); i++)
		e = g_environ_unsetenv(e, drop[i]);
	e = g_environ_setenv(e, "TERM_PROGRAM", "G4_Terminal", TRUE);
	e = g_environ_setenv(e, "TERM_PROGRAM_VERSION", TERM_VERSION, TRUE);
	return e;
}

static gboolean close_later(gpointer data)
{
	Tab *t = data;
	t->close_id = 0;
	tab_close(t, FALSE);
	return G_SOURCE_REMOVE;
}

/* The command has ended. Without --hold the tab closes, unless the command failed at
 * once (its message would vanish with it). Otherwise, as on the Mac, it says so in
 * the terminal and waits to be closed. */
static void on_exited(VteTerminal *vt, int status, Tab *t)
{
	t->exited = TRUE;
	gboolean failed = !(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	gboolean quick = g_get_monotonic_time() - t->started < 3 * G_USEC_PER_SEC;
	if (!t->hold && !(failed && quick)) {
		if (!t->close_id)
			t->close_id = g_idle_add(close_later, t);
		return;
	}
	glong col, row;
	vte_terminal_get_cursor_position(vt, &col, &row);
	g_autofree char *msg = g_strdup_printf("%s\r\n\033[0;2m[Process completed]\033[0m\033[?25l",
					       col ? "\r\n" : "");
	vte_terminal_feed(vt, msg, -1);
	tab_refresh(t);
}

static void on_spawned(VteTerminal *vt, GPid pid, GError *err, gpointer data)
{
	char *what = data;
	Tab *t = g_object_get_data(G_OBJECT(vt), "term-tab");
	if (t && err) {
		t->exited = TRUE;
		gboolean missing = g_error_matches(err, G_SPAWN_ERROR, G_SPAWN_ERROR_NOENT) ||
				   g_error_matches(err, G_IO_ERROR, G_IO_ERROR_NOT_FOUND) ||
				   strstr(err->message, "No such file");
		g_autofree char *msg = g_strdup_printf("\033[31m%s: %s\033[0m\r\n\r\n"
						       "\033[0;2m[Process completed]\033[0m\033[?25l",
						       what, missing ? "command not found" : err->message);
		vte_terminal_feed(vt, msg, -1);
		tab_refresh(t);
	} else if (t) {
		t->pid = pid;
		tab_refresh(t);
	}
	g_free(what);
}

static void tab_spawn(Tab *t, char **argv, const char *dir, char **env)
{
	g_autofree char *shell = NULL, *login = NULL;
	char *shell_argv[3];
	GSpawnFlags flags = G_SPAWN_SEARCH_PATH | G_SPAWN_SEARCH_PATH_FROM_ENVP | VTE_SPAWN_NO_PARENT_ENVV |
			    VTE_SPAWN_NO_SYSTEMD_SCOPE;
	if (!argv || !argv[0]) {
		/* A login shell, as the Mac's Terminal starts: "-bash". */
		shell = user_shell(env);
		g_autofree char *base = g_path_get_basename(shell);
		login = g_strconcat("-", base, NULL);
		shell_argv[0] = shell;
		shell_argv[1] = login;
		shell_argv[2] = NULL;
		argv = shell_argv;
		flags |= G_SPAWN_FILE_AND_ARGV_ZERO;
	}
	g_auto(GStrv) envv = child_env(env);
	g_free(t->cmd);
	t->cmd = g_path_get_basename(argv[0]);
	t->started = g_get_monotonic_time();
	vte_terminal_spawn_async(t->vt, VTE_PTY_DEFAULT, dir, argv, envv, flags, NULL, NULL, NULL, -1, NULL,
				 on_spawned, g_strdup(argv[0]));
}

/* Where a tab starts: --working-directory; for a command, where g4-terminal was run
 * (as xfce4-terminal); a shell, at home. */
static char *start_dir(const Spec *s, const char *cwd, char **env)
{
	const char *home = g_environ_getenv(env, "HOME");
	if (!home || !g_file_test(home, G_FILE_TEST_IS_DIR))
		home = g_get_home_dir();
	char *dir = NULL;
	if (s && s->workdir) {
		dir = g_path_is_absolute(s->workdir) || !cwd ? g_strdup(s->workdir)
							     : g_build_filename(cwd, s->workdir, NULL);
	} else if (s && s->argv && cwd) {
		dir = g_strdup(cwd);
	} else if (cwd && !s) {
		dir = g_strdup(cwd);   /* a new tab, beside the last */
	}
	if (!dir || !g_file_test(dir, G_FILE_TEST_IS_DIR)) {
		g_free(dir);
		dir = g_strdup(home);
	}
	return dir;
}

/* ---- Tabs ---- */

static void tab_free(Tab *t)
{
	g_signal_handlers_disconnect_by_data(t->vt, t);
	g_object_set_data(G_OBJECT(t->vt), "term-tab", NULL);
	if (t->flash_id)
		g_source_remove(t->flash_id);
	if (t->refresh_id)
		g_source_remove(t->refresh_id);
	if (t->close_id)
		g_source_remove(t->close_id);
	if (t->menu)
		gtk_widget_destroy(t->menu);
	g_free(t->menu_url);
	g_free(t->title);
	g_free(t->family);
	g_free(t->proc);
	g_free(t->cmd);
	g_free(t);
}

static void on_vt_destroy(GtkWidget *vt, Tab *t)
{
	(void)vt;
	tab_free(t);
}

static void on_close_clicked(GtkButton *b, Tab *t)
{
	(void)b;
	tab_close(t, TRUE);
}

static GtkWidget *tab_label(Tab *t)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	GtkWidget *close = gtk_button_new_with_label("×");
	gtk_button_set_relief(GTK_BUTTON(close), GTK_RELIEF_NONE);
	gtk_widget_set_focus_on_click(close, FALSE);
	gtk_widget_set_tooltip_text(close, "Close Tab");
	gtk_style_context_add_class(gtk_widget_get_style_context(close), "tab-close");
	g_signal_connect(close, "clicked", G_CALLBACK(on_close_clicked), t);
	t->label = gtk_label_new("Terminal");
	gtk_label_set_ellipsize(GTK_LABEL(t->label), PANGO_ELLIPSIZE_END);
	gtk_label_set_width_chars(GTK_LABEL(t->label), 4);
	gtk_widget_set_hexpand(t->label, TRUE);
	/* The label centred, as the Mac's: as much room on the right as the button takes. */
	GtkWidget *spacer = gtk_label_new(NULL);
	GtkSizeGroup *sg = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
	gtk_size_group_add_widget(sg, close);
	gtk_size_group_add_widget(sg, spacer);
	g_object_unref(sg);
	gtk_box_pack_start(GTK_BOX(box), close, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), t->label, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(box), spacer, FALSE, FALSE, 0);
	gtk_widget_show_all(box);
	return box;
}

static Tab *tab_new(Win *w, const Spec *s, const char *cwd, char **env, Tab *from)
{
	Tab *t = g_new0(Tab, 1);
	t->w = w;
	if (s) {
		t->hold = s->hold;
		t->title = g_strdup(s->title);
	}

	/* Its look: --profile, the tab it's opened beside, or Preferences'. */
	const Profile *p = s ? profile_find(s->profile) : NULL;
	t->own_profile = p != NULL;
	if (!p && from) {
		p = from->profile;
		t->own_profile = from->own_profile;
	}
	t->profile = p ? p : profile_default();
	t->size = settings.font_size;
	if (from) {
		t->size = from->size;
		t->own_size = from->own_size;
		t->family = g_strdup(from->family);
	}
	if (s && s->font) {
		PangoFontDescription *d = pango_font_description_from_string(s->font);
		if (pango_font_description_get_family(d))
			t->family = g_strdup(pango_font_description_get_family(d));
		if (pango_font_description_get_size(d) > 0) {
			t->size = pango_font_description_get_size(d) / PANGO_SCALE;
			t->own_size = TRUE;
		}
		pango_font_description_free(d);
	}
	if (s && s->zoom != 1) {
		t->size = (int)(t->size * s->zoom + .5);
		t->own_size = TRUE;
	}
	t->size = CLAMP(t->size, MIN_POINTS, MAX_POINTS);

	t->vt = VTE_TERMINAL(vte_terminal_new());
	VteTerminal *vt = t->vt;
	g_object_set_data(G_OBJECT(vt), "term-tab", t);
	vte_terminal_set_scrollback_lines(vt, SCROLLBACK);
	vte_terminal_set_scroll_on_output(vt, FALSE);
	vte_terminal_set_scroll_on_keystroke(vt, TRUE);
	vte_terminal_set_scroll_on_insert(vt, TRUE);
	vte_terminal_set_audible_bell(vt, FALSE);
	vte_terminal_set_cursor_blink_mode(vt, VTE_CURSOR_BLINK_OFF);
	vte_terminal_set_cursor_shape(vt, VTE_CURSOR_SHAPE_BLOCK);
	vte_terminal_set_bold_is_bright(vt, TRUE);
	vte_terminal_set_mouse_autohide(vt, TRUE);
	vte_terminal_set_allow_hyperlink(vt, TRUE);
	vte_terminal_set_word_char_exceptions(vt, "-#%&+,./:=?@_~");
	if (url_regex) {
		int tag = vte_terminal_match_add_regex(vt, url_regex, 0);
		vte_terminal_match_set_cursor_name(vt, tag, "pointer");
	}

	t->page = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(t->page), "term-page");
	g_object_set_data(G_OBJECT(t->page), "term-tab", t);
	gtk_box_pack_start(GTK_BOX(t->page), GTK_WIDGET(vt), TRUE, TRUE, 0);
	GtkWidget *sb = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(vt)));
	gtk_box_pack_start(GTK_BOX(t->page), sb, FALSE, FALSE, 0);

	tab_apply_profile(t);
	tab_apply_font(t);

	/* The size: --geometry, the tab beside it, or 80×24. */
	Tab *now = cur_tab(w);
	if (s && s->cols)
		vte_terminal_set_size(vt, s->cols, s->rows);
	else if (now)
		vte_terminal_set_size(vt, vte_terminal_get_column_count(now->vt), vte_terminal_get_row_count(now->vt));
	else
		vte_terminal_set_size(vt, 80, 24);

	g_signal_connect(vt, "destroy", G_CALLBACK(on_vt_destroy), t);
	g_signal_connect(vt, "child-exited", G_CALLBACK(on_exited), t);
	g_signal_connect(vt, "contents-changed", G_CALLBACK(on_contents), t);
	g_signal_connect(vt, "termprop-changed::" VTE_TERMPROP_XTERM_TITLE, G_CALLBACK(on_title), t);
	g_signal_connect(vt, "bell", G_CALLBACK(on_bell), t);
	g_signal_connect_after(vt, "draw", G_CALLBACK(on_draw_after), t);
	g_signal_connect(vt, "button-press-event", G_CALLBACK(on_click), t);
	g_signal_connect(vt, "setup-context-menu", G_CALLBACK(on_setup_menu), t);
	g_signal_connect_after(vt, "size-allocate", G_CALLBACK(on_vt_allocate), t);
	GtkTargetList *tl = gtk_target_list_new(NULL, 0);
	gtk_target_list_add_uri_targets(tl, 0);
	gtk_target_list_add_text_targets(tl, 1);
	gtk_drag_dest_set(GTK_WIDGET(vt), GTK_DEST_DEFAULT_ALL, NULL, 0, GDK_ACTION_COPY);
	gtk_drag_dest_set_target_list(GTK_WIDGET(vt), tl);
	gtk_target_list_unref(tl);
	g_signal_connect(vt, "drag-data-received", G_CALLBACK(on_drop), t);

	gtk_widget_show_all(t->page);
	int n = gtk_notebook_append_page(w->nb, t->page, tab_label(t));
	gtk_notebook_set_tab_reorderable(w->nb, t->page, TRUE);
	gtk_container_child_set(GTK_CONTAINER(w->nb), t->page, "tab-expand", TRUE, "tab-fill", TRUE, NULL);
	tabs_visible(w);
	gtk_notebook_set_current_page(w->nb, n);
	gtk_widget_grab_focus(GTK_WIDGET(vt));

	g_autofree char *from_dir = from ? tab_cwd(from) : NULL;
	g_autofree char *dir = start_dir(s, from ? from_dir : cwd, env);
	tab_spawn(t, s ? s->argv : NULL, dir, env);
	return t;
}

/* ---- Closing, and asking first ---- */

typedef struct {
	GtkWidget *page;    /* the tab to close, or NULL: the window (or all of them) */
	GtkWidget *win;
	gboolean quit;
} Ask;

static void quit_all(void)
{
	GList *wins = all_wins();
	for (GList *l = wins; l; l = l->next) {
		Win *w = l->data;
		w->confirmed = TRUE;
		gtk_widget_destroy(GTK_WIDGET(w->win));
	}
	g_list_free(wins);
	g_application_quit(G_APPLICATION(term_app));
}

static void on_ask(GtkDialog *d, int response, Ask *a)
{
	if (response == GTK_RESPONSE_ACCEPT) {
		if (a->quit) {
			quit_all();
		} else if (a->page) {
			Tab *t = page_tab(a->page);
			if (t)
				tab_close(t, FALSE);
		} else if (a->win) {
			Win *w = win_of(GTK_WINDOW(a->win));
			if (w)
				win_close(w, FALSE);
		}
	}
	gtk_widget_destroy(GTK_WIDGET(d));
}

/* The question goes (answered, or with its window): forget it. */
static void on_ask_gone(GtkWidget *d, Ask *a)
{
	(void)d;
	if (a->page)
		g_object_remove_weak_pointer(G_OBJECT(a->page), (gpointer *)&a->page);
	if (a->win)
		g_object_remove_weak_pointer(G_OBJECT(a->win), (gpointer *)&a->win);
	g_free(a);
}

static void ask(Win *w, Tab *t, gboolean quit, const char *busy)
{
	const char *what = quit ? "quit Terminal" : t ? "close this tab" : "close this window";
	GtkWidget *d = gtk_message_dialog_new(w->win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE, "Do you want to %s?", what);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d),
		"%s will terminate the running processes in it: %s.",
		quit ? "Quitting Terminal" : t ? "Closing this tab" : "Closing this window", busy);
	gtk_dialog_add_buttons(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL, quit ? "Quit" : "Close",
			       GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	Ask *a = g_new0(Ask, 1);
	a->quit = quit;
	if (t) {
		a->page = t->page;
		g_object_add_weak_pointer(G_OBJECT(a->page), (gpointer *)&a->page);
	} else {
		a->win = GTK_WIDGET(w->win);
		g_object_add_weak_pointer(G_OBJECT(a->win), (gpointer *)&a->win);
	}
	g_signal_connect(d, "response", G_CALLBACK(on_ask), a);
	g_signal_connect(d, "destroy", G_CALLBACK(on_ask_gone), a);
	gtk_window_present(GTK_WINDOW(d));
}

static void win_close(Win *w, gboolean ask_first)
{
	if (ask_first) {
		g_autofree char *busy = win_busy(w);
		if (busy) {
			ask(w, NULL, FALSE, busy);
			return;
		}
	}
	w->confirmed = TRUE;
	gtk_widget_destroy(GTK_WIDGET(w->win));
}

static void tab_close(Tab *t, gboolean ask_first)
{
	Win *w = t->w;
	if (w->dying)
		return;
	if (gtk_notebook_get_n_pages(w->nb) <= 1) {
		win_close(w, ask_first);
		return;
	}
	if (ask_first) {
		g_autofree char *busy = tab_busy(t);
		if (busy) {
			ask(w, t, FALSE, busy);
			return;
		}
	}
	gtk_widget_destroy(t->page);
}

static void term_quit(Win *from)
{
	GString *s = g_string_new(NULL);
	GList *wins = all_wins();
	for (GList *l = wins; l; l = l->next) {
		GList *tabs = win_tabs(l->data);
		for (GList *k = tabs; k; k = k->next)
			add_busy(s, k->data);
		g_list_free(tabs);
	}
	g_list_free(wins);
	if (s->len)
		ask(from, NULL, TRUE, s->str);
	else
		quit_all();
	g_string_free(s, TRUE);
}

/* Is Command (Super) held now? */
static gboolean command_held(Win *w)
{
	GdkKeymap *km = gdk_keymap_get_for_display(gtk_widget_get_display(GTK_WIDGET(w->win)));
	return (gdk_keymap_get_modifier_state(km) & (GDK_MOD4_MASK | GDK_SUPER_MASK)) != 0;
}

static gboolean on_delete(GtkWidget *wd, GdkEvent *e, Win *w)
{
	(void)wd; (void)e;
	if (w->confirmed)
		return FALSE;
	/* Window Maker takes Command-W itself (its CloseKey) and asks the window to close:
	 * with tabs, that's the tab, as on the Mac. The close button closes them all. */
	if (gtk_notebook_get_n_pages(w->nb) > 1 && command_held(w)) {
		Tab *t = cur_tab(w);
		if (t)
			tab_close(t, TRUE);
		return TRUE;
	}
	g_autofree char *busy = win_busy(w);
	if (!busy)
		return FALSE;
	ask(w, NULL, FALSE, busy);
	return TRUE;
}

/* ---- Find (Command-F) ---- */

static void find_run(Win *w, gboolean older)
{
	Tab *t = cur_tab(w);
	if (!t)
		return;
	const char *text = gtk_entry_get_text(GTK_ENTRY(w->find_entry));
	GtkStyleContext *sc = gtk_widget_get_style_context(w->find_entry);
	if (!*text) {
		vte_terminal_search_set_regex(t->vt, NULL, 0);
		g_clear_pointer(&w->find_text, g_free);
		gtk_style_context_remove_class(sc, "error");
		return;
	}
	VteRegex *now = vte_terminal_search_get_regex(t->vt);
	if (!now || g_strcmp0(text, w->find_text)) {
		g_autofree char *pat = g_regex_escape_string(text, -1);
		VteRegex *rx = vte_regex_new_for_search(pat, -1, VTE_REGEX_FLAGS_DEFAULT | PCRE2_MULTILINE |
							PCRE2_CASELESS, NULL);
		if (!rx)
			return;
		vte_terminal_search_set_regex(t->vt, rx, 0);
		vte_regex_unref(rx);
		vte_terminal_search_set_wrap_around(t->vt, TRUE);
		g_free(w->find_text);
		w->find_text = g_strdup(text);
	}
	gboolean found = older ? vte_terminal_search_find_previous(t->vt) : vte_terminal_search_find_next(t->vt);
	if (found)
		gtk_style_context_remove_class(sc, "error");
	else
		gtk_style_context_add_class(sc, "error");
}

static void find_show(Win *w)
{
	if (!gtk_widget_get_visible(w->find))
		win_hold_size(w, cur_tab(w));   /* the bar adds to the window, as the tab bar does */
	gtk_widget_show(w->find);
	gtk_widget_grab_focus(w->find_entry);
	gtk_editable_select_region(GTK_EDITABLE(w->find_entry), 0, -1);
}

static void find_hide(Win *w)
{
	if (gtk_widget_get_visible(w->find))
		win_hold_size(w, cur_tab(w));
	gtk_widget_hide(w->find);
	Tab *t = cur_tab(w);
	if (t) {
		vte_terminal_search_set_regex(t->vt, NULL, 0);
		gtk_widget_grab_focus(GTK_WIDGET(t->vt));
	}
	g_clear_pointer(&w->find_text, g_free);
}

static void on_find_changed(GtkSearchEntry *e, Win *w) { (void)e; find_run(w, TRUE); }
static void on_find_older(GtkButton *b, Win *w) { (void)b; find_run(w, TRUE); }
static void on_find_newer(GtkButton *b, Win *w) { (void)b; find_run(w, FALSE); }
static void on_find_done(GtkButton *b, Win *w) { (void)b; find_hide(w); }

static gboolean on_find_key(GtkWidget *wd, GdkEventKey *e, Win *w)
{
	(void)wd;
	if (e->keyval == GDK_KEY_Escape) {
		find_hide(w);
		return TRUE;
	}
	if (e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter) {
		find_run(w, !(e->state & GDK_SHIFT_MASK));
		return TRUE;
	}
	return FALSE;
}

static GtkWidget *find_bar(Win *w)
{
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "find-bar");
	w->find_entry = gtk_search_entry_new();
	gtk_entry_set_width_chars(GTK_ENTRY(w->find_entry), 26);
	gtk_entry_set_placeholder_text(GTK_ENTRY(w->find_entry), "Find");
	g_signal_connect(w->find_entry, "search-changed", G_CALLBACK(on_find_changed), w);
	g_signal_connect(w->find_entry, "key-press-event", G_CALLBACK(on_find_key), w);
	GtkWidget *older = gtk_button_new_with_label("↑");
	gtk_widget_set_tooltip_text(older, "Previous (Return)");
	g_signal_connect(older, "clicked", G_CALLBACK(on_find_older), w);
	GtkWidget *newer = gtk_button_new_with_label("↓");
	gtk_widget_set_tooltip_text(newer, "Next (Shift-Return)");
	g_signal_connect(newer, "clicked", G_CALLBACK(on_find_newer), w);
	GtkWidget *done = gtk_button_new_with_label("Done");
	g_signal_connect(done, "clicked", G_CALLBACK(on_find_done), w);
	GtkWidget *pair = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(pair), "linked");
	gtk_box_pack_start(GTK_BOX(pair), older, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pair), newer, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bar), done, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bar), pair, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(bar), w->find_entry, FALSE, FALSE, 0);
	gtk_widget_show_all(bar);
	gtk_widget_set_no_show_all(bar, TRUE);
	gtk_widget_hide(bar);
	return bar;
}

/* ---- Keys: Command (the Mac's key, Super here) and Ctrl-Shift ---- */

static gboolean tab_step(Win *w, int step)
{
	int n = gtk_notebook_get_n_pages(w->nb);
	if (n < 2)
		return FALSE;
	gtk_notebook_set_current_page(w->nb, (gtk_notebook_get_current_page(w->nb) + step + n) % n);
	return TRUE;
}

/* The key's own symbol: what it types without Shift (Command-Shift-[ is "[" here). */
static guint plain_key(GdkEventKey *e)
{
	guint kv = 0;
	GdkKeymap *km = gdk_keymap_get_for_display(gdk_window_get_display(e->window));
	if (!gdk_keymap_translate_keyboard_state(km, e->hardware_keycode, 0, e->group, &kv, NULL, NULL, NULL))
		kv = e->keyval;
	return gdk_keyval_to_lower(kv);
}

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, Win *w)
{
	(void)wd;
	GdkModifierType m = e->state;
	gboolean cmd = (m & (GDK_SUPER_MASK | GDK_MOD4_MASK)) != 0;
	gboolean ctrl = (m & GDK_CONTROL_MASK) != 0, shift = (m & GDK_SHIFT_MASK) != 0;
	gboolean alt = (m & GDK_MOD1_MASK) != 0;
	guint kv = e->keyval;
	Tab *t = cur_tab(w);
	if (!t || alt)
		return FALSE;

	if (ctrl && !cmd) {
		if (!shift && (kv == GDK_KEY_Page_Up || kv == GDK_KEY_KP_Page_Up))
			return tab_step(w, -1);
		if (!shift && (kv == GDK_KEY_Page_Down || kv == GDK_KEY_KP_Page_Down))
			return tab_step(w, 1);
		if (kv == GDK_KEY_Tab || kv == GDK_KEY_ISO_Left_Tab)
			return tab_step(w, shift ? -1 : 1);
	}
	if (!(cmd || (ctrl && shift)) || (cmd && ctrl))
		return FALSE;

	gboolean in_find = gtk_widget_has_focus(w->find_entry);
	guint k = plain_key(e);
	if (kv == GDK_KEY_KP_Add)
		k = GDK_KEY_plus;
	else if (kv == GDK_KEY_KP_Subtract)
		k = GDK_KEY_minus;
	else if (kv == GDK_KEY_KP_0 || kv == GDK_KEY_KP_Insert)
		k = GDK_KEY_0;

	switch (k) {
	case GDK_KEY_t:
		tab_new(w, NULL, NULL, w->env, t);
		return TRUE;
	case GDK_KEY_n:
		term_new_window(g_get_home_dir(), w->env);
		return TRUE;
	case GDK_KEY_w:
		if (cmd && shift)
			win_close(w, TRUE);
		else
			tab_close(t, TRUE);
		return TRUE;
	case GDK_KEY_q:
		if (cmd)
			term_quit(w);
		else
			win_close(w, TRUE);
		return TRUE;
	case GDK_KEY_c:
		if (in_find)
			g_signal_emit_by_name(w->find_entry, "copy-clipboard");
		else
			tab_copy(t);
		return TRUE;
	case GDK_KEY_v:
		if (in_find)
			g_signal_emit_by_name(w->find_entry, "paste-clipboard");
		else
			vte_terminal_paste_clipboard(t->vt);
		return TRUE;
	case GDK_KEY_a:
		if (!cmd)
			return FALSE;
		if (in_find)
			gtk_editable_select_region(GTK_EDITABLE(w->find_entry), 0, -1);
		else
			vte_terminal_select_all(t->vt);
		return TRUE;
	case GDK_KEY_f:
		find_show(w);
		return TRUE;
	case GDK_KEY_g:
		if (!cmd)
			return FALSE;
		if (!gtk_widget_get_visible(w->find))
			find_show(w);
		else
			find_run(w, !shift);
		return TRUE;
	case GDK_KEY_k:
		tab_clear(t);
		return TRUE;
	case GDK_KEY_comma:
		prefs_show(w->win);
		return TRUE;
	case GDK_KEY_bracketleft:
		tab_step(w, -1);
		return TRUE;
	case GDK_KEY_bracketright:
		tab_step(w, 1);
		return TRUE;
	case GDK_KEY_equal:
	case GDK_KEY_plus:
		win_zoom(w, 1);
		return TRUE;
	case GDK_KEY_minus:
		win_zoom(w, -1);
		return TRUE;
	case GDK_KEY_0:
		win_zoom(w, 0);
		return TRUE;
	default:
		if (cmd && !shift && k >= GDK_KEY_1 && k <= GDK_KEY_9) {
			if ((int)(k - GDK_KEY_1) < gtk_notebook_get_n_pages(w->nb))
				gtk_notebook_set_current_page(w->nb, (int)(k - GDK_KEY_1));
			return TRUE;
		}
		return FALSE;
	}
}

/* ---- Windows ---- */

static void on_switch(GtkNotebook *nb, GtkWidget *page, guint n, Win *w)
{
	(void)nb; (void)n;
	Tab *t = page_tab(page);
	if (!t || w->dying)
		return;
	if (gtk_widget_get_visible(w->find)) {
		vte_terminal_search_set_regex(t->vt, NULL, 0);
		g_clear_pointer(&w->find_text, g_free);
	}
	gtk_widget_grab_focus(GTK_WIDGET(t->vt));
	tab_refresh(t);
	win_queue_layout(w);
}

static void on_page_removed(GtkNotebook *nb, GtkWidget *page, guint n, Win *w)
{
	(void)nb; (void)page; (void)n;
	if (w->dying)
		return;
	if (gtk_notebook_get_n_pages(w->nb) == 0) {
		w->confirmed = TRUE;
		gtk_widget_destroy(GTK_WIDGET(w->win));
		return;
	}
	tabs_visible(w);
	Tab *t = cur_tab(w);
	if (t)
		tab_refresh(t);
}

static void on_win_destroy(GtkWidget *wd, Win *w)
{
	(void)wd;
	w->dying = TRUE;
	if (w->layout_id)
		g_source_remove(w->layout_id);
	if (w->poll_id)
		g_source_remove(w->poll_id);
	w->layout_id = w->poll_id = 0;
}

static void win_free(gpointer data, GObject *gone)
{
	(void)gone;
	Win *w = data;
	g_strfreev(w->env);
	g_free(w->find_text);
	g_free(w->shown);
	g_free(w);
}

/* Is something compositing the screen (so a see-through window shows what's behind)?
 * G4 Linux's g4-compositor doesn't announce itself (_NET_WM_CM_S0), so look for it. */
static gboolean composited(GdkScreen *screen)
{
	if (gdk_screen_is_composited(screen))
		return TRUE;
	static int found = -1;
	if (found < 0) {
		found = 0;
		GDir *d = g_dir_open("/proc", 0, NULL);
		const char *n;
		while (d && !found && (n = g_dir_read_name(d))) {
			if (!g_ascii_isdigit(n[0]))
				continue;
			g_autofree char *name = proc_name(atoi(n));
			found = name && !strcmp(name, "g4-compositor");
		}
		if (d)
			g_dir_close(d);
	}
	return found;
}

static Win *win_new(const Spec *s, char **env)
{
	Win *w = g_new0(Win, 1);
	w->env = g_strdupv(env);
	GtkWidget *win = gtk_application_window_new(term_app);
	w->win = GTK_WINDOW(win);
	g_object_set_data(G_OBJECT(win), "term-win", w);
	g_object_weak_ref(G_OBJECT(win), win_free, w);
	gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(win), FALSE);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "g4term");
	gtk_window_set_title(w->win, "Terminal");

	/* Pro is see-through where something composites the screen. */
	const Profile *p = s ? profile_find(s->profile) : NULL;
	if (!p)
		p = profile_default();
	GdkScreen *screen = gtk_widget_get_screen(win);
	if (p->opacity < 1 && gdk_screen_get_rgba_visual(screen) && composited(screen)) {
		gtk_widget_set_visual(win, gdk_screen_get_rgba_visual(screen));
		gtk_widget_set_app_paintable(win, TRUE);
		gtk_style_context_add_class(gtk_widget_get_style_context(win), "translucent");
		w->rgba = TRUE;
	}
	if (s && s->role)
		gtk_window_set_role(w->win, s->role);

	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	w->find = find_bar(w);
	gtk_box_pack_start(GTK_BOX(box), w->find, FALSE, FALSE, 0);
	w->nb = GTK_NOTEBOOK(gtk_notebook_new());
	gtk_notebook_set_show_border(w->nb, FALSE);
	gtk_notebook_set_show_tabs(w->nb, FALSE);
	gtk_notebook_set_scrollable(w->nb, TRUE);
	gtk_box_pack_start(GTK_BOX(box), GTK_WIDGET(w->nb), TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(win), box);
	gtk_widget_show(GTK_WIDGET(w->nb));
	gtk_widget_show(box);

	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), w);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete), w);
	g_signal_connect(win, "destroy", G_CALLBACK(on_win_destroy), w);
	g_signal_connect(win, "notify::is-active", G_CALLBACK(on_active), w);
	g_signal_connect_after(w->nb, "switch-page", G_CALLBACK(on_switch), w);
	g_signal_connect(w->nb, "page-removed", G_CALLBACK(on_page_removed), w);

	if (s && s->has_pos)
		gtk_window_move(w->win, s->x, s->y);
	if (s && s->maximize)
		gtk_window_maximize(w->win);
	if (s && s->fullscreen)
		gtk_window_fullscreen(w->win);
	return w;
}

/* G4_TERMINAL_TIMING=1: how long the first window took to appear. */
static gboolean on_first_map(GtkWidget *wd, GdkEvent *e, gpointer data)
{
	(void)e; (void)data;
	g_signal_handlers_disconnect_by_func(wd, on_first_map, NULL);
	g_printerr("g4-terminal: first window on screen %.0f ms after starting\n",
		   (g_get_monotonic_time() - term_started) / 1000.0);
	return FALSE;
}

void term_new_window(const char *cwd, char **env)
{
	Win *w = win_new(NULL, env);
	tab_new(w, NULL, cwd ? cwd : g_get_home_dir(), env, NULL);
	gtk_window_present(w->win);
}

void term_open(Request *r, const char *cwd, char **env)
{
	if (r->prefs)
		prefs_show(NULL);
	Win *made = NULL;   /* the last window this request opened */
	GList *show = NULL;
	for (guint i = 0; i < r->specs->len; i++) {
		Spec *s = r->specs->pdata[i];
		Win *w = NULL;
		if (s->tab) {
			w = made;
			if (!w) {
				GList *wins = all_wins();
				w = wins ? wins->data : NULL;
				g_list_free(wins);
			}
		}
		if (!w)
			w = made = win_new(s, env);
		tab_new(w, s, cwd, env, NULL);
		if (!g_list_find(show, w))
			show = g_list_append(show, w);
	}
	static gboolean timed;
	if (!timed && show && g_getenv("G4_TERMINAL_TIMING")) {
		Win *w = show->data;
		g_signal_connect(w->win, "map-event", G_CALLBACK(on_first_map), NULL);
	}
	timed = TRUE;
	for (GList *l = show; l; l = l->next) {
		Win *w = l->data;
		gtk_window_present(w->win);
		Spec *first = r->specs->len ? r->specs->pdata[0] : NULL;
		if (first && first->minimize)
			gtk_window_iconify(w->win);
	}
	g_list_free(show);
}

/* Preferences changed: the tabs that follow them follow. */
void term_settings_changed(const char *old_profile, int old_size)
{
	(void)old_profile;
	GList *wins = all_wins();
	for (GList *l = wins; l; l = l->next) {
		Win *w = l->data;
		GList *tabs = win_tabs(w);
		gboolean refont = FALSE;
		for (GList *k = tabs; k; k = k->next) {
			Tab *t = k->data;
			if (!t->own_profile && t->profile != profile_default()) {
				t->profile = profile_default();
				tab_apply_profile(t);
			}
			if (!t->own_size && t->size != settings.font_size && old_size != settings.font_size)
				refont = TRUE;
		}
		if (refont) {
			win_hold_size(w, cur_tab(w));
			for (GList *k = tabs; k; k = k->next) {
				Tab *t = k->data;
				if (!t->own_size) {
					t->size = settings.font_size;
					tab_apply_font(t);
				}
			}
		}
		g_list_free(tabs);
	}
	g_list_free(wins);
}

/* ---- G4_TERMINAL_TEST: the keys' commands, one every two seconds, on the newest
 * window (for testing where nothing can press the keys): bigger, smaller, actual,
 * clear, find=TEXT, tab, next, bell, close, quit. ---- */

static gboolean test_step(gpointer data)
{
	char **steps = data;
	static int i;
	GList *wins = all_wins();
	Win *w = wins ? wins->data : NULL;
	g_list_free(wins);
	Tab *t = w ? cur_tab(w) : NULL;
	if (!t || !steps[i]) {
		g_strfreev(steps);
		return G_SOURCE_REMOVE;
	}
	const char *s = steps[i++];
	g_printerr("g4-terminal: test: %s\n", s);
	if (!strcmp(s, "bigger"))
		win_zoom(w, 1);
	else if (!strcmp(s, "smaller"))
		win_zoom(w, -1);
	else if (!strcmp(s, "actual"))
		win_zoom(w, 0);
	else if (!strcmp(s, "clear"))
		tab_clear(t);
	else if (g_str_has_prefix(s, "find=")) {
		find_show(w);
		gtk_entry_set_text(GTK_ENTRY(w->find_entry), s + 5);
		find_run(w, TRUE);
	} else if (!strcmp(s, "tab"))
		tab_new(w, NULL, NULL, w->env, t);
	else if (!strcmp(s, "next"))
		tab_step(w, 1);
	else if (!strcmp(s, "bell"))
		on_bell(t->vt, t);
	else if (!strcmp(s, "close"))
		tab_close(t, TRUE);
	else if (!strcmp(s, "quit"))
		term_quit(w);
	return G_SOURCE_CONTINUE;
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

/* ---- Starting ---- */

static const char base_css[] =
	".g4term vte-terminal { padding: 2px 3px 2px 5px; background-color: transparent; }\n"
	".g4term.translucent, .g4term.translucent notebook, .g4term.translucent notebook > stack,"
	" .g4term.translucent .term-page { background-color: transparent; }\n"
	".g4term scrollbar slider { min-width: 6px; border-width: 2px; }\n"
	/* Tabs, as Files' (and the reference's): a darker band, the tab in front in the toolbar's grey, names in the
	 * middle, × only under the pointer */
	".g4term notebook > header.top { padding: 0; background-color: mix(@g4_toolbar, @g4_text, 0.07); background-image: none;"
	" border: none; border-bottom: 1px solid @g4_toolbar_line; box-shadow: none; }\n"
	".g4term notebook > header > tabs { margin: 0; }\n"
	".g4term notebook > header > tabs > tab { margin: 0; padding: 1px 4px; min-height: 20px; border: none;"
	" border-radius: 0; border-left: 1px solid @g4_toolbar_line; background-color: transparent; background-image: none;"
	" color: @g4_text_secondary; box-shadow: none; outline: none; }\n"
	".g4term notebook > header > tabs > tab:first-child { border-left: none; }\n"
	".g4term notebook > header > tabs > tab:hover { background-color: mix(@g4_toolbar, @g4_text, 0.11); }\n"
	".g4term notebook > header > tabs > tab:checked { background-color: @g4_toolbar; color: @g4_text; }\n"
	".g4term notebook > header > tabs > tab label { font-weight: normal; font-size: 12px; }\n"
	".g4term tab button.tab-close { opacity: 0; }\n"
	".g4term tab:hover button.tab-close { opacity: 1; }\n"
	".g4term tab button.tab-close { min-width: 16px; min-height: 16px; padding: 0; margin: 0;"
	" border-radius: 8px; border: none; background: none; box-shadow: none; color: @g4_text_secondary; }\n"
	".g4term tab button.tab-close:hover { background-color: @g4_hover; color: @g4_text; }\n"
	".g4term .find-bar { padding: 4px 8px; background-color: @g4_window; border-bottom: 1px solid @g4_toolbar_line; }\n"
	".g4term .find-bar entry.error { color: @g4_destructive; }\n";

void term_startup(void)
{
	profiles_init();
	settings_load();
	/* WM_CLASS g4-terminal.Terminal: the menu bar calls it Terminal. */
	gdk_set_program_class("Terminal");
	gtk_window_set_default_icon_name("g4-terminal");

	/* Links: http(s), ftp, file, and www. — not a closing bracket or full stop after one. */
	g_autoptr(GError) rerr = NULL;
	url_regex = vte_regex_new_for_match(
		"(?:(?:https?|ftp|file)://|www\\.)[^\\s<>\"'`{}\\[\\]|\\\\^]*[^\\s<>\"'`{}\\[\\]|\\\\^.,;:!?)]",
		-1, VTE_REGEX_FLAGS_DEFAULT | PCRE2_MULTILINE | PCRE2_CASELESS, &rerr);
	if (!url_regex)
		g_printerr("g4-terminal: links won't be found: %s\n", rerr->message);

	const char *test = g_getenv("G4_TERMINAL_TEST");
	if (test && *test)
		g_timeout_add(2000, test_step, g_strsplit(test, ",", -1));

	g_autofree char *pcss = profiles_css();
	g_autofree char *all = g_strconcat(base_css, pcss, NULL);
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, all, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);
}
