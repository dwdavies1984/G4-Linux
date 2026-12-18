/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-polkit-dialog: the window of G4 Linux's password prompt (g4-polkit-agent), as the
 * Mac's:
 *
 *   [padlock]  Software Update wants to make changes.
 *              Enter your password to allow this.
 *
 *              User Name:  Dylan Davies         (a choice, if polkit offers several)
 *               Password:  ••••••••
 *                                               [Cancel]  [OK]
 *
 * The agent starts it for each request and tells it what to show over its standard
 * input; it says what was typed over its standard output (talk.h), and goes when the
 * agent closes its input. It is the only part of the prompt that loads GTK, so GTK is
 * in memory only while someone is being asked.
 *
 * What is typed leaves here once, in the "answer" line, whose copies are wiped. */
#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "talk.h"

static struct {
	char *program, *message, *icon;
	GPtrArray *people;              /* char *: who may answer, as shown */
	GtkWidget *win, *choose, *pass, *note, *ok, *spin;
	gboolean error_shown;
} D;

static void say_note(const char *text, gboolean error)
{
	if (!D.note)
		return;
	gtk_label_set_text(GTK_LABEL(D.note), text ? text : "");
	GtkStyleContext *sc = gtk_widget_get_style_context(D.note);
	if (error)
		gtk_style_context_add_class(sc, "g4-auth-error");
	else
		gtk_style_context_remove_class(sc, "g4-auth-error");
	D.error_shown = error && text && *text;
}

static void busy(gboolean on)
{
	if (!D.pass)
		return;
	gtk_widget_set_sensitive(D.pass, !on);
	gtk_widget_set_sensitive(D.ok, !on);
	if (D.choose)
		gtk_widget_set_sensitive(D.choose, !on);
	if (on)
		gtk_spinner_start(GTK_SPINNER(D.spin));
	else
		gtk_spinner_stop(GTK_SPINNER(D.spin));
	gtk_widget_set_visible(D.spin, on);
}

static gboolean shake_step(gpointer u)
{
	GtkWidget *w = u;
	if (gtk_widget_in_destruction(w) || !gtk_widget_get_visible(w))
		return G_SOURCE_REMOVE;
	int *n = g_object_get_data(G_OBJECT(w), "g4-shake"), x0 = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "g4-x"));
	static const int at[] = {-10, 10, -8, 8, -5, 5, -2, 0};
	int x, y;
	gtk_window_get_position(GTK_WINDOW(w), &x, &y);
	gtk_window_move(GTK_WINDOW(w), x0 + at[*n], y);
	if (++*n < (int)G_N_ELEMENTS(at))
		return G_SOURCE_CONTINUE;
	g_object_set_data(G_OBJECT(w), "g4-shake", NULL);
	return G_SOURCE_REMOVE;
}

/* Wrong: the window shakes its head, as the Mac's does. */
static void shake(GtkWidget *w)
{
	if (g_object_get_data(G_OBJECT(w), "g4-shake"))
		return;
	int x, y;
	gtk_window_get_position(GTK_WINDOW(w), &x, &y);
	g_object_set_data_full(G_OBJECT(w), "g4-shake", g_new0(int, 1), g_free);
	g_object_set_data(G_OBJECT(w), "g4-x", GINT_TO_POINTER(x));
	g_timeout_add_full(G_PRIORITY_DEFAULT, 40, shake_step, g_object_ref(w), g_object_unref);
}

/* ---- Answers, to the agent ---- */

/* OK: the person chosen and what was typed, in one line; every copy wiped after. */
static void on_ok(GtkWidget *w, gpointer u)
{
	(void)w;
	(void)u;
	if (!gtk_widget_get_sensitive(D.ok))
		return;
	const char *typed = gtk_entry_get_text(GTK_ENTRY(D.pass));
	int n = D.choose ? gtk_combo_box_get_active(GTK_COMBO_BOX(D.choose)) : 0;
	gchar *b64 = g_base64_encode((const guchar *)typed, strlen(typed));
	gchar *line = g_strdup_printf("answer %d %s\n", n < 0 ? 0 : n, b64);
	size_t len = strlen(line), done = 0;
	while (done < len) {
		ssize_t k = write(STDOUT_FILENO, line + done, len - done);
		if (k <= 0)
			break;
		done += k;
	}
	explicit_bzero(b64, strlen(b64));
	explicit_bzero(line, len);
	g_free(b64);
	g_free(line);
	say_note("", FALSE);
	busy(TRUE);
}

static void dismiss(void)
{
	if (write(STDOUT_FILENO, "cancel\n", 7) < 0) {
		/* (the agent has gone already) */
	}
	if (D.pass)
		gtk_entry_set_text(GTK_ENTRY(D.pass), "");
	if (D.win)
		gtk_widget_hide(D.win);
	gtk_main_quit();
}

static void on_cancel(GtkWidget *w, gpointer u)
{
	(void)w;
	(void)u;
	dismiss();
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w;
	(void)e;
	(void)u;
	dismiss();
	return TRUE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w;
	(void)u;
	if (e->keyval == GDK_KEY_Escape) {
		dismiss();
		return TRUE;
	}
	return FALSE;
}

/* ---- The window ---- */

/* The Mac's padlock, drawn: the shackle, and the body with a keyhole; the asking
 * program's icon (or the action's) in the corner. */
static gboolean draw_lock(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w;
	(void)u;
	double cx = 34, top = 6;
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_arc(cr, cx, top + 19, 13, G_PI, 2 * G_PI);
	cairo_line_to(cr, cx + 13, top + 30);
	cairo_move_to(cr, cx - 13, top + 19);
	cairo_line_to(cr, cx - 13, top + 30);
	cairo_set_line_width(cr, 6.5);
	cairo_pattern_t *steel = cairo_pattern_create_linear(cx - 16, 0, cx + 16, 0);
	cairo_pattern_add_color_stop_rgb(steel, 0, .62, .63, .66);
	cairo_pattern_add_color_stop_rgb(steel, .45, .92, .93, .95);
	cairo_pattern_add_color_stop_rgb(steel, 1, .55, .56, .59);
	cairo_set_source(cr, steel);
	cairo_stroke(cr);
	cairo_pattern_destroy(steel);
	double bx = cx - 22, by = top + 28, bw = 44, bh = 34, rr = 6;
	cairo_new_sub_path(cr);
	cairo_arc(cr, bx + bw - rr, by + rr, rr, -G_PI / 2, 0);
	cairo_arc(cr, bx + bw - rr, by + bh - rr, rr, 0, G_PI / 2);
	cairo_arc(cr, bx + rr, by + bh - rr, rr, G_PI / 2, G_PI);
	cairo_arc(cr, bx + rr, by + rr, rr, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
	cairo_pattern_t *gold = cairo_pattern_create_linear(0, by, 0, by + bh);
	cairo_pattern_add_color_stop_rgb(gold, 0, .99, .83, .38);
	cairo_pattern_add_color_stop_rgb(gold, 1, .86, .56, .13);
	cairo_set_source(cr, gold);
	cairo_fill_preserve(cr);
	cairo_pattern_destroy(gold);
	cairo_set_source_rgba(cr, .45, .28, .02, .55);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	cairo_arc(cr, cx, by + 13, 4, 0, 2 * G_PI);
	cairo_move_to(cr, cx - 2, by + 15);
	cairo_line_to(cr, cx - 3, by + 25);
	cairo_line_to(cr, cx + 3, by + 25);
	cairo_line_to(cr, cx + 2, by + 15);
	cairo_set_source_rgba(cr, .35, .2, .02, .75);
	cairo_fill(cr);
	if (D.icon && *D.icon) {
		g_autoptr(GdkPixbuf) p = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), D.icon, 30,
								  GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
		if (p) {
			gdk_cairo_set_source_pixbuf(cr, p, 40, 42);
			cairo_paint(cr);
		}
	}
	return FALSE;
}

static GtkWidget *label(const char *text, const char *class, int width_chars)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	if (width_chars)
		gtk_label_set_max_width_chars(GTK_LABEL(l), width_chars);
	if (class)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), class);
	return l;
}

static void show_window(void)
{
	if (D.win || !D.people->len)
		return;
	GtkWidget *w = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	D.win = w;
	gtk_window_set_title(GTK_WINDOW(w), D.program ? D.program : "Password");
	gtk_window_set_resizable(GTK_WINDOW(w), FALSE);
	gtk_window_set_position(GTK_WINDOW(w), GTK_WIN_POS_CENTER);
	gtk_window_set_keep_above(GTK_WINDOW(w), TRUE);
	gtk_window_set_type_hint(GTK_WINDOW(w), GDK_WINDOW_TYPE_HINT_DIALOG);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(w), TRUE);
	gtk_window_set_urgency_hint(GTK_WINDOW(w), TRUE);
	gtk_window_set_icon_name(GTK_WINDOW(w), "dialog-password");
	gtk_style_context_add_class(gtk_widget_get_style_context(w), "g4-auth");
	g_signal_connect(w, "delete-event", G_CALLBACK(on_delete), NULL);
	g_signal_connect(w, "key-press-event", G_CALLBACK(on_key), NULL);

	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	gtk_container_set_border_width(GTK_CONTAINER(row), 18);
	gtk_container_add(GTK_CONTAINER(w), row);
	GtkWidget *lock = gtk_drawing_area_new();
	gtk_widget_set_size_request(lock, 72, 76);
	gtk_widget_set_valign(lock, GTK_ALIGN_START);
	g_signal_connect(lock, "draw", G_CALLBACK(draw_lock), NULL);
	gtk_box_pack_start(GTK_BOX(row), lock, FALSE, FALSE, 0);

	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);
	g_autofree char *heading = g_strdup_printf("%s wants to make changes.", D.program ? D.program : "A program");
	gtk_box_pack_start(GTK_BOX(col), label(heading, "g4-auth-title", 36), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), label("Enter your password to allow this.", "g4-auth-text", 40), FALSE, FALSE, 0);
	if (D.message && *D.message)
		gtk_box_pack_start(GTK_BOX(col), label(D.message, "g4-auth-detail", 46), FALSE, FALSE, 0);

	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
	gtk_widget_set_margin_top(grid, 12);
	GtkWidget *l1 = label("User Name:", "g4-auth-key", 0), *l2 = label("Password:", "g4-auth-key", 0);
	gtk_label_set_xalign(GTK_LABEL(l1), 1);
	gtk_label_set_xalign(GTK_LABEL(l2), 1);
	gtk_grid_attach(GTK_GRID(grid), l1, 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), l2, 0, 1, 1, 1);
	if (D.people->len > 1) {
		/* Several may answer: the person at the Mac first (the agent's order). */
		D.choose = gtk_combo_box_text_new();
		for (guint i = 0; i < D.people->len; i++)
			gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(D.choose), D.people->pdata[i]);
		gtk_combo_box_set_active(GTK_COMBO_BOX(D.choose), 0);
		gtk_grid_attach(GTK_GRID(grid), D.choose, 1, 0, 1, 1);
	} else {
		gtk_grid_attach(GTK_GRID(grid), label(D.people->pdata[0], "g4-auth-name", 0), 1, 0, 1, 1);
	}
	D.pass = gtk_entry_new();
	gtk_entry_set_visibility(GTK_ENTRY(D.pass), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(D.pass), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_activates_default(GTK_ENTRY(D.pass), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(D.pass), 24);
	gtk_widget_set_hexpand(D.pass, TRUE);
	gtk_grid_attach(GTK_GRID(grid), D.pass, 1, 1, 1, 1);
	gtk_box_pack_start(GTK_BOX(col), grid, FALSE, FALSE, 0);

	D.note = label("", "g4-auth-note", 46);
	gtk_widget_set_margin_top(D.note, 4);
	gtk_box_pack_start(GTK_BOX(col), D.note, FALSE, FALSE, 0);

	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_top(buttons, 10);
	D.spin = gtk_spinner_new();
	gtk_box_pack_start(GTK_BOX(buttons), D.spin, FALSE, FALSE, 0);
	D.ok = gtk_button_new_with_label("OK");
	GtkWidget *cancel = gtk_button_new_with_label("Cancel");
	gtk_style_context_add_class(gtk_widget_get_style_context(D.ok), "suggested-action");
	gtk_widget_set_size_request(D.ok, 78, -1);
	gtk_widget_set_size_request(cancel, 78, -1);
	gtk_box_pack_end(GTK_BOX(buttons), D.ok, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(buttons), cancel, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), buttons, FALSE, FALSE, 0);
	g_signal_connect(D.ok, "clicked", G_CALLBACK(on_ok), NULL);
	g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel), NULL);
	gtk_widget_set_can_default(D.ok, TRUE);
	gtk_window_set_default(GTK_WINDOW(w), D.ok);

	gtk_widget_show_all(w);
	gtk_widget_hide(D.spin);
	gtk_widget_grab_focus(D.pass);
	gtk_window_present_with_time(GTK_WINDOW(w), GDK_CURRENT_TIME);
}

/* ---- What the agent says ---- */

static char *value(const char *b64)
{
	gsize len = 0;
	guchar *v = g_base64_decode(b64 ? b64 : "", &len);
	char *s = g_strndup((const char *)v, len);
	g_free(v);
	return s;
}

static void heard(char *line)
{
	char *sp = strchr(line, ' ');
	const char *arg = sp ? sp + 1 : NULL;
	if (sp)
		*sp = 0;
	g_autofree char *v = arg ? value(arg) : NULL;
	if (!strcmp(line, "program"))
		g_free(D.program), D.program = g_steal_pointer(&v);
	else if (!strcmp(line, "message"))
		g_free(D.message), D.message = g_steal_pointer(&v);
	else if (!strcmp(line, "icon"))
		g_free(D.icon), D.icon = g_steal_pointer(&v);
	else if (!strcmp(line, "person") && v)
		g_ptr_array_add(D.people, g_steal_pointer(&v));
	else if (!strcmp(line, "show"))
		show_window();
	else if (!D.win)
		return;
	else if (!strcmp(line, "prompt") || !strcmp(line, "prompt-shown")) {
		/* A second question (a code, a new password): asked in the same field. */
		busy(FALSE);
		say_note(v, FALSE);
		gtk_entry_set_visibility(GTK_ENTRY(D.pass), !strcmp(line, "prompt-shown"));
		gtk_entry_set_text(GTK_ENTRY(D.pass), "");
		gtk_widget_grab_focus(D.pass);
	} else if (!strcmp(line, "note")) {
		say_note(v, FALSE);
	} else if (!strcmp(line, "error")) {
		say_note(v, TRUE);
	} else if (!strcmp(line, "wrong")) {
		busy(FALSE);
		gtk_entry_set_visibility(GTK_ENTRY(D.pass), FALSE);
		gtk_entry_set_text(GTK_ENTRY(D.pass), "");
		gtk_widget_grab_focus(D.pass);
		if (!D.error_shown)
			say_note("That password didn’t work. Try again.", TRUE);
		shake(D.win);
	}
}

static gboolean on_input(GIOChannel *ch, GIOCondition cond, gpointer u)
{
	(void)cond;
	(void)u;
	for (;;) {
		gchar *line = NULL;
		gsize len = 0;
		GIOStatus st = g_io_channel_read_line(ch, &line, &len, NULL, NULL);
		if (st == G_IO_STATUS_NORMAL && line) {
			g_strchomp(line);
			heard(line);
			g_free(line);
			if (g_io_channel_get_buffer_condition(ch) & G_IO_IN)
				continue;
			return G_SOURCE_CONTINUE;
		}
		g_free(line);
		if (st == G_IO_STATUS_AGAIN)
			return G_SOURCE_CONTINUE;
		/* The agent is done (or gone): so is this. */
		if (D.pass)
			gtk_entry_set_text(GTK_ENTRY(D.pass), "");
		gtk_main_quit();
		return G_SOURCE_REMOVE;
	}
}

static const char *CSS =
	".g4-auth .g4-auth-title { font-family: Inter; font-weight: 700; font-size: 13px; color: #1d1d1f; }"
	".g4-auth .g4-auth-text { font-family: Inter; font-size: 12px; color: #1d1d1f; }"
	".g4-auth .g4-auth-detail { font-family: Inter; font-size: 11px; color: #6e6e73; margin-top: 2px; }"
	".g4-auth .g4-auth-key { font-family: Inter; font-size: 12px; color: #1d1d1f; }"
	".g4-auth .g4-auth-name { font-family: Inter; font-size: 12px; font-weight: 600; color: #1d1d1f; }"
	".g4-auth .g4-auth-note { font-family: Inter; font-size: 11px; color: #6e6e73; }"
	".g4-auth .g4-auth-note.g4-auth-error { color: #d70015; }";

int main(int argc, char **argv)
{
	g_set_prgname("g4-polkit-dialog");
	g_set_application_name("Password");
	signal(SIGPIPE, SIG_IGN);
	gtk_init(&argc, &argv);
	D.people = g_ptr_array_new_with_free_func(g_free);
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	GIOChannel *in = g_io_channel_unix_new(STDIN_FILENO);
	g_io_channel_set_flags(in, G_IO_FLAG_NONBLOCK, NULL);
	g_io_add_watch(in, G_IO_IN | G_IO_HUP | G_IO_ERR, on_input, NULL);
	gtk_main();
	return 0;
}
