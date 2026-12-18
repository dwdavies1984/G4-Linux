/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Users & Login: your picture and name, your password, and logging in by itself.
 *
 *   The picture   ~/.face, which the lock screen shows (a 256-pixel square PNG, made
 *                 here from the picture chosen), and a copy for the login window, which
 *                 can't read home folders: /var/lib/g4linux/pictures/LOGIN.png, put
 *                 there by the helper (its "picture" action: no password, your own).
 *   The name      the account's full name (GECOS), through the helper (usermod -c), with
 *                 your own password.
 *   The password  passwd(1), in a pseudo-terminal (passwd.c).
 *   Login         automatic login, /etc/g4linux/login.conf's autologin=, through the
 *                 helper with an administrator's password. */
#define _GNU_SOURCE
#include "settings.h"

#include <glib/gstdio.h>
#include <math.h>
#include <pwd.h>
#include <string.h>
#include <unistd.h>

#define FACE 76

static const double COLOURS[6][6] = {     /* g4-login's circles: top and bottom colours */
	{.45, .82, .98, .05, .46, .93}, {.99, .72, .40, .93, .37, .16}, {.60, .88, .45, .18, .62, .30},
	{.86, .56, .90, .52, .22, .62}, {.99, .55, .58, .86, .16, .30}, {.99, .85, .42, .96, .62, .10}};

static GtkWidget *face_area, *name_entry, *name_label, *auto_switch;
static cairo_surface_t *face;
static char *real_name;                 /* as the system has it */
static int colour;
static gboolean filling;

/* ---- Who ---- */

static void read_me(void)
{
	struct passwd *me = getpwuid(getuid());
	g_auto(GStrv) gecos = g_strsplit(me && me->pw_gecos ? me->pw_gecos : "", ",", 2);
	g_free(real_name);
	real_name = g_strdup(gecos[0] ? gecos[0] : "");
	/* The colour the login window gives this account: its place among the accounts. */
	struct passwd *p;
	int i = 0;
	colour = 0;
	setpwent();
	while ((p = getpwent()) && i < 5) {
		if (p->pw_uid < 1000 || p->pw_uid >= 60000 || !p->pw_shell || strstr(p->pw_shell, "nologin") || strstr(p->pw_shell, "/false"))
			continue;
		if (p->pw_uid == getuid()) {
			colour = i;
			break;
		}
		i++;
	}
	endpwent();
}

static void load_face(void)
{
	g_clear_pointer(&face, cairo_surface_destroy);
	g_autofree char *f = g_build_filename(g_get_home_dir(), ".face", NULL);
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file_at_scale(f, FACE * 2, FACE * 2, TRUE, NULL);
	if (p)
		face = gdk_cairo_surface_create_from_pixbuf(p, 2, NULL);
}

/* The account's picture, or the login window's circle with its initial, r pixels
 * across the middle of w (also the Show All window's, beside the name). */
void account_face_draw(GtkWidget *w, cairo_t *cr, double r)
{
	if (!real_name) {
		read_me();
		load_face();
	}
	double x = gtk_widget_get_allocated_width(w) / 2.0, y = gtk_widget_get_allocated_height(w) / 2.0;
	cairo_arc(cr, x, y + 1, r, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 0, 0, 0, .18);
	cairo_fill(cr);
	if (face) {
		cairo_save(cr);
		cairo_arc(cr, x, y, r, 0, 2 * G_PI);
		cairo_clip(cr);
		int fw = cairo_image_surface_get_width(face) / 2, fh = cairo_image_surface_get_height(face) / 2;
		double k = 2 * r / MIN(fw, fh);
		cairo_translate(cr, x - fw * k / 2, y - fh * k / 2);
		cairo_scale(cr, k, k);
		cairo_set_source_surface(cr, face, 0, 0);
		cairo_paint(cr);
		cairo_restore(cr);
	} else {
		const double *c = COLOURS[colour % 6];
		cairo_pattern_t *g = cairo_pattern_create_linear(0, y - r, 0, y + r);
		cairo_pattern_add_color_stop_rgb(g, 0, c[0], c[1], c[2]);
		cairo_pattern_add_color_stop_rgb(g, 1, c[3], c[4], c[5]);
		cairo_arc(cr, x, y, r, 0, 2 * G_PI);
		cairo_set_source(cr, g);
		cairo_fill(cr);
		cairo_pattern_destroy(g);
		const char *n = real_name && *real_name ? real_name : g_get_user_name();
		gunichar first = g_unichar_toupper(g_utf8_validate(n, -1, NULL) ? g_utf8_get_char(n) : '?');
		char letter[8] = {0};
		g_unichar_to_utf8(first ? first : '?', letter);
		PangoLayout *l = gtk_widget_create_pango_layout(w, letter);
		g_autofree char *font = g_strdup_printf("Inter Semi-Bold %dpx", (int)(r * .95));
		PangoFontDescription *fd = pango_font_description_from_string(font);
		pango_layout_set_font_description(l, fd);
		pango_font_description_free(fd);
		int tw, th;
		pango_layout_get_pixel_size(l, &tw, &th);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, x - tw / 2.0, y - th / 2.0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	cairo_new_path(cr);
	cairo_arc(cr, x, y, r - .75, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 1, 1, 1, .55);
	cairo_set_line_width(cr, 1.5);
	cairo_stroke(cr);
}

const char *account_name(void)
{
	if (!real_name)
		read_me();
	return *real_name ? real_name : g_get_user_name();
}

void account_refresh(void)
{
	read_me();
	load_face();
}

static gboolean on_face_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	account_face_draw(w, cr, FACE / 2.0);
	return FALSE;
}

/* ---- The picture ---- */

static void on_picture_done(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	/* The lock screen has it already (~/.face); only the login window would miss it. */
	if (!ok && error)
		message("The login window couldn't be given your picture.", error);
}

/* A square from the middle of the picture, 256 pixels, as PNG. */
static GBytes *square_png(const char *file, GError **e)
{
	int w = 0, h = 0;
	if (!gdk_pixbuf_get_file_info(file, &w, &h) || w < 1 || h < 1) {
		g_set_error_literal(e, G_FILE_ERROR, G_FILE_ERROR_INVAL, "That file isn't a picture.");
		return NULL;
	}
	double k = 256.0 / MIN(w, h);
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file_at_scale(file, (int)ceil(w * k), (int)ceil(h * k), TRUE, e);
	if (!p)
		return NULL;
	int pw = gdk_pixbuf_get_width(p), ph = gdk_pixbuf_get_height(p), side = MIN(MIN(pw, ph), 256);
	g_autoptr(GdkPixbuf) sq = gdk_pixbuf_new_subpixbuf(p, (pw - side) / 2, (ph - side) / 2, side, side);
	char *buf = NULL;
	gsize len = 0;
	if (!gdk_pixbuf_save_to_buffer(sq, &buf, &len, "png", e, NULL))
		return NULL;
	return g_bytes_new_take(buf, len);
}

static void use_picture(const char *file)
{
	g_autoptr(GError) e = NULL;
	g_autoptr(GBytes) png = square_png(file, &e);
	if (!png) {
		message("That picture couldn't be used.", e ? e->message : NULL);
		return;
	}
	g_autofree char *f = g_build_filename(g_get_home_dir(), ".face", NULL);
	gsize n;
	const char *d = g_bytes_get_data(png, &n);
	if (!g_file_set_contents(f, d, n, &e)) {
		message("Your picture couldn't be saved.", e->message);
		return;
	}
	load_face();
	gtk_widget_queue_draw(face_area);
	const char *args[] = {"picture", NULL};
	run_helper(args, png, on_picture_done, NULL);
}

static void on_choose(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	GtkWidget *d = gtk_file_chooser_dialog_new("Choose Your Picture", GTK_WINDOW(settings_window), GTK_FILE_CHOOSER_ACTION_OPEN,
						   "Cancel", GTK_RESPONSE_CANCEL, "Choose", GTK_RESPONSE_ACCEPT, NULL);
	gtk_window_set_default_size(GTK_WINDOW(d), 700, 470);     /* within the 12-inch's screen */
	GtkFileFilter *pics = gtk_file_filter_new();
	gtk_file_filter_set_name(pics, "Pictures");
	gtk_file_filter_add_mime_type(pics, "image/jpeg");
	gtk_file_filter_add_mime_type(pics, "image/png");
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), pics);
	g_autofree char *pictures = g_build_filename(g_get_home_dir(), "Pictures", NULL);
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), g_file_test(pictures, G_FILE_TEST_IS_DIR) ? pictures : g_get_home_dir());
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *file = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
		gtk_widget_destroy(d);
		if (file)
			use_picture(file);
		return;
	}
	gtk_widget_destroy(d);
}

static void on_remove(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	g_autofree char *f = g_build_filename(g_get_home_dir(), ".face", NULL);
	g_unlink(f);
	load_face();
	gtk_widget_queue_draw(face_area);
	const char *args[] = {"picture-remove", NULL};
	run_helper(args, NULL, on_picture_done, NULL);
}

static gboolean on_face_click(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 1)
		return FALSE;
	GtkWidget *menu = gtk_menu_new();
	GtkWidget *a = gtk_menu_item_new_with_label("Choose a Picture…"), *b = gtk_menu_item_new_with_label("Remove Picture");
	g_signal_connect(a, "activate", G_CALLBACK(on_choose), NULL);
	g_signal_connect(b, "activate", G_CALLBACK(on_remove), NULL);
	gtk_widget_set_sensitive(b, face != NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), a);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), b);
	gtk_widget_show_all(menu);
	gtk_menu_attach_to_widget(GTK_MENU(menu), w, NULL);
	gtk_menu_popup_at_widget(GTK_MENU(menu), w, GDK_GRAVITY_SOUTH, GDK_GRAVITY_NORTH, (GdkEvent *)e);
	return TRUE;
}

/* ---- The name ---- */

static void fill_name(void)
{
	filling = TRUE;
	gtk_entry_set_text(GTK_ENTRY(name_entry), real_name);
	gtk_label_set_text(GTK_LABEL(name_label), *real_name ? real_name : g_get_user_name());
	g_autofree char *says = g_strdup_printf("Log in as %s automatically", *real_name ? real_name : g_get_user_name());
	gtk_button_set_label(GTK_BUTTON(auto_switch), says);
	filling = FALSE;
}

static void on_name_done(gboolean ok, const char *error, gpointer u)
{
	char *want = u;
	if (ok) {
		g_free(real_name);
		real_name = want;
		want = NULL;
		gtk_widget_queue_draw(face_area);
	} else if (error) {
		message("Your name couldn't be changed.", error);
	}
	g_free(want);
	fill_name();
	gtk_widget_set_sensitive(name_entry, TRUE);
}

static void name_commit(void)
{
	if (filling)
		return;
	g_autofree char *want = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(name_entry))));
	if (!strcmp(want, real_name))
		return;
	if (!*want || strpbrk(want, ":,=\\") || strlen(want) > 64) {
		message("That name can't be used.", "A name can't be empty, longer than 64 letters, or have : , = or \\ in it.");
		fill_name();
		return;
	}
	gtk_widget_set_sensitive(name_entry, FALSE);
	const char *args[] = {"real-name", want, NULL};
	run_helper(args, NULL, on_name_done, g_strdup(want));
}
static void on_name_activate(GtkEntry *e, gpointer u) { (void)e; (void)u; name_commit(); }
static gboolean on_name_focus_out(GtkWidget *w, GdkEvent *e, gpointer u) { (void)w; (void)e; (void)u; name_commit(); return FALSE; }

/* ---- The password ---- */

typedef struct {
	GtkWidget *dialog, *old_e, *new_e, *again_e, *error, *spinner, *ok;
	gboolean busy;          /* passwd is running: the dialog stays until it's done */
} PwDialog;

static gboolean on_pw_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e;
	return ((PwDialog *)u)->busy;
}

static void on_pw_done(gboolean ok, const char *error, gpointer u)
{
	PwDialog *d = u;
	d->busy = FALSE;
	gtk_spinner_stop(GTK_SPINNER(d->spinner));
	gtk_widget_set_sensitive(d->dialog, TRUE);
	if (ok) {
		gtk_dialog_response(GTK_DIALOG(d->dialog), GTK_RESPONSE_OK);
		return;
	}
	gtk_label_set_text(GTK_LABEL(d->error), error ? error : "The password wasn't changed.");
	gtk_widget_show(d->error);
	gtk_entry_set_text(GTK_ENTRY(d->new_e), "");
	gtk_entry_set_text(GTK_ENTRY(d->again_e), "");
	gtk_widget_grab_focus(d->old_e);
}

static void on_pw_response(GtkDialog *dialog, int response, gpointer u)
{
	PwDialog *d = u;
	if (response != GTK_RESPONSE_APPLY)
		return;
	g_signal_stop_emission_by_name(dialog, "response");
	const char *o = gtk_entry_get_text(GTK_ENTRY(d->old_e)), *n = gtk_entry_get_text(GTK_ENTRY(d->new_e));
	const char *a = gtk_entry_get_text(GTK_ENTRY(d->again_e));
	const char *problem = !*n ? "Type the new password." : strcmp(n, a) ? "The new password and its second typing don't match."
				: strchr(n, '\n') ? "A password can't have a new line in it." : NULL;
	if (problem) {
		gtk_label_set_text(GTK_LABEL(d->error), problem);
		gtk_widget_show(d->error);
		return;
	}
	gtk_widget_hide(d->error);
	gtk_widget_set_sensitive(d->dialog, FALSE);
	gtk_spinner_start(GTK_SPINNER(d->spinner));
	d->busy = TRUE;
	passwd_change(o, n, on_pw_done, d);
}

static GtkWidget *pw_entry(GtkWidget *grid, int row, const char *label)
{
	GtkWidget *l = gtk_label_new(label), *e = gtk_entry_new();
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	gtk_entry_set_visibility(GTK_ENTRY(e), FALSE);
	gtk_entry_set_input_purpose(GTK_ENTRY(e), GTK_INPUT_PURPOSE_PASSWORD);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_widget_set_hexpand(e, TRUE);
	gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), e, 1, row, 1, 1);
	return e;
}

static void on_password(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	PwDialog d = {0};
	d.dialog = gtk_dialog_new_with_buttons("Change Password", GTK_WINDOW(settings_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					       "Cancel", GTK_RESPONSE_CANCEL, NULL);
	d.ok = gtk_dialog_add_button(GTK_DIALOG(d.dialog), "Change Password", GTK_RESPONSE_APPLY);
	gtk_style_context_add_class(gtk_widget_get_style_context(d.ok), "suggested-action");
	gtk_dialog_set_default_response(GTK_DIALOG(d.dialog), GTK_RESPONSE_APPLY);
	gtk_window_set_resizable(GTK_WINDOW(d.dialog), FALSE);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d.dialog));
	g_object_set(area, "margin", 18, "spacing", 10, NULL);
	GtkWidget *t = gtk_label_new("Change the password for this account. Use it at the lock screen and the login window.");
	gtk_label_set_line_wrap(GTK_LABEL(t), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(t), 46);
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_box_pack_start(GTK_BOX(area), t, FALSE, FALSE, 0);
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
	d.old_e = pw_entry(grid, 0, "Old password:");
	d.new_e = pw_entry(grid, 1, "New password:");
	d.again_e = pw_entry(grid, 2, "Verify:");
	gtk_box_pack_start(GTK_BOX(area), grid, FALSE, FALSE, 0);
	GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	d.spinner = gtk_spinner_new();
	d.error = gtk_label_new("");
	gtk_label_set_line_wrap(GTK_LABEL(d.error), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(d.error), 46);
	gtk_label_set_xalign(GTK_LABEL(d.error), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(d.error), "g4s-note");
	gtk_box_pack_start(GTK_BOX(bottom), d.spinner, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bottom), d.error, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(area), bottom, FALSE, FALSE, 0);
	g_signal_connect(d.dialog, "response", G_CALLBACK(on_pw_response), &d);
	g_signal_connect(d.dialog, "delete-event", G_CALLBACK(on_pw_delete), &d);
	gtk_widget_show_all(d.dialog);
	gtk_widget_hide(d.error);
	int r;
	while ((r = gtk_dialog_run(GTK_DIALOG(d.dialog))) == GTK_RESPONSE_APPLY || d.busy)
		;
	gtk_widget_destroy(d.dialog);
	if (r == GTK_RESPONSE_OK)
		message("Your password has been changed.", "Use the new one at the lock screen, the login window, and when "
							   "System Settings or the App Store asks.");
}

/* ---- Logging in by itself ---- */

static gboolean autologin_is_me(void)
{
	g_autofree char *f = sys_path("/etc/g4linux/login.conf");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	const char *v = kv_get(kv, "autologin");
	return v && !strcmp(v, g_get_user_name());
}

static void fill_auto(void)
{
	filling = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(auto_switch), autologin_is_me());
	filling = FALSE;
}

static void on_auto_done(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	if (!ok && error)
		message("Automatic login couldn't be changed.", error);
	fill_auto();
}

static void on_auto(GObject *o, GParamSpec *ps, gpointer u)
{
	(void)ps; (void)u;
	if (filling)
		return;
	const char *args[] = {"autologin", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(o)) ? "on" : "off", NULL};
	run_helper(args, NULL, on_auto_done, NULL);
}

/* ---- The pane ---- */

void users_shown(void)
{
	read_me();
	load_face();
	fill_name();
	fill_auto();
	gtk_widget_queue_draw(face_area);
}

GtkWidget *users_build(void)
{
	GtkWidget *page = page_new();
	read_me();

	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	gtk_widget_set_margin_top(top, 16);
	face_area = gtk_drawing_area_new();
	gtk_widget_set_size_request(face_area, FACE + 6, FACE + 6);
	gtk_widget_add_events(face_area, GDK_BUTTON_PRESS_MASK);
	gtk_widget_set_tooltip_text(face_area, "Click to choose your picture");
	g_signal_connect(face_area, "draw", G_CALLBACK(on_face_draw), NULL);
	g_signal_connect(face_area, "button-press-event", G_CALLBACK(on_face_click), NULL);
	gtk_box_pack_start(GTK_BOX(top), face_area, FALSE, FALSE, 0);
	GtkWidget *who = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_valign(who, GTK_ALIGN_CENTER);
	name_label = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(name_label), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(name_label), "g4s-big");
	gtk_box_pack_start(GTK_BOX(who), name_label, FALSE, FALSE, 0);
	g_autofree char *acct = g_strdup_printf("Account: %s%s", g_get_user_name(), in_group("wheel") ? " · Administrator" : "");
	gtk_box_pack_start(GTK_BOX(who), note_new(acct), FALSE, FALSE, 0);
	GtkWidget *edit = gtk_button_new_with_label("Choose a Picture…");
	gtk_widget_set_halign(edit, GTK_ALIGN_START);
	gtk_widget_set_margin_top(edit, 6);
	g_signal_connect_swapped(edit, "clicked", G_CALLBACK(on_choose), NULL);
	gtk_box_pack_start(GTK_BOX(who), edit, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), who, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(page), top, FALSE, FALSE, 0);

	GtkWidget *g = group_new(page, "Account");
	name_entry = gtk_entry_new();
	gtk_entry_set_max_length(GTK_ENTRY(name_entry), 64);
	g_signal_connect(name_entry, "activate", G_CALLBACK(on_name_activate), NULL);
	g_signal_connect(name_entry, "focus-out-event", G_CALLBACK(on_name_focus_out), NULL);
	group_row(g, "Full name", name_entry);
	GtkWidget *pw = gtk_button_new_with_label("Change Password…");
	g_signal_connect(pw, "clicked", G_CALLBACK(on_password), NULL);
	group_row(g, "Password", pw);

	g = group_new(page, "Login");
	auto_switch = switch_new(FALSE, G_CALLBACK(on_auto), NULL);
	group_row(g, "Log in automatically", auto_switch);
	row_note(page, "When this Mac starts up it goes straight to your desktop, without the login window. "
				   "After you log out, the login window shows as usual. Changing this needs an administrator's password.");
	users_shown();
	return page;
}
