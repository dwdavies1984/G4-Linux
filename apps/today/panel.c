/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The panel: frosted glass the height of the screen between the menu bar and the Dock,
 * PANEL_W wide, at the right. A plain override-redirect window (as the menu bar's
 * menus are): it slides in, a few frames at 30 a second, and takes the pointer and
 * keyboard while it's open, so a click outside it, or Escape, closes it.
 *
 * Today: Night Shift and Do Not Disturb, the date with a line about the day, and the
 * widgets. Notifications: the day's history (notes.c). Edit: which widgets, in what
 * order, and their settings.
 *
 * Closed, it costs nothing: its one timer (the minute, for the clocks and the line for
 * now) runs only while it's open, and nothing is read until it opens again. */
#include "today.h"

#include <stdlib.h>
#include <string.h>
#include <glib/gstdio.h>

#define FRAMES 6                /* the slide: 6 frames, 30 a second... */
#define FRAME_MS 33
#define SLIDE_MS (FRAMES * FRAME_MS)    /* ...and done in 0.2 s, however slow a frame */

GtkApplication *app;
gboolean keep_running;
gint64 timing_from;

static GtkWidget *win, *stack, *tab_today, *tab_notes, *today_scroll, *widgets_box, *edit_box, *bottom;
static GtkWidget *date_label, *weather_line, *cal_line, *ns_switch, *dnd_switch, *edit_btn;
static cairo_surface_t *glass;
static gboolean shown, dark, setting, first_draw_pending, built_widgets;
static int px, py, ph;
static guint anim_id, tick_id;
static int anim_step;
static gboolean anim_out;
static gint64 anim_from, anim_last, anim_gap;
static gboolean held;
static GPtrArray *last_events, *last_rems;
static int fetch_serial;

gboolean panel_shown(void)
{
	return shown;
}

gboolean panel_dark(void)
{
	return dark;
}

/* ---- Night Shift: System Settings' night tint ---- */

static char *displays_file(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "displays", NULL);
}

static gboolean night_on(void)
{
	g_autofree char *f = displays_file();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_KEEP_COMMENTS, NULL))
		return FALSE;
	g_autofree char *mode = g_key_file_get_string(k, "Night Tint", "mode", NULL);
	if (!g_strcmp0(mode, "on"))
		return TRUE;
	if (g_strcmp0(mode, "scheduled"))
		return FALSE;
	g_autofree char *from = g_key_file_get_string(k, "Night Tint", "from", NULL);
	g_autofree char *to = g_key_file_get_string(k, "Night Tint", "to", NULL);
	int fh = 21, fm = 0, th = 7, tm = 0;
	if (from)
		sscanf(from, "%d:%d", &fh, &fm);
	if (to)
		sscanf(to, "%d:%d", &th, &tm);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	int m = g_date_time_get_hour(now) * 60 + g_date_time_get_minute(now), a = fh * 60 + fm, b = th * 60 + tm;
	return a <= b ? m >= a && m < b : m >= a || m < b;
}

/* On or off now. (A schedule chosen in System Settings is kept as "from" and "to":
 * choosing Scheduled there again brings it back.) g4-settingsd sees the file change
 * and colours the screens. */
static void night_set(gboolean on)
{
	g_autofree char *f = displays_file();
	g_autofree char *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_load_from_file(k, f, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_string(k, "Night Tint", "mode", on ? "on" : "off");
	if (!g_key_file_has_key(k, "Night Tint", "warmth", NULL))
		g_key_file_set_integer(k, "Night Tint", "warmth", 50);
	g_key_file_save_to_file(k, f, NULL);
}

/* ---- Do Not Disturb ---- */

static char *dnd_file(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "do-not-disturb", NULL);
}

static gboolean dnd_on(void)
{
	g_autofree char *f = dnd_file(), *t = NULL;
	return g_file_get_contents(f, &t, NULL, NULL) && g_ascii_strtoll(t, NULL, 10) > g_get_real_time() / G_USEC_PER_SEC;
}

/* On until 6 in the morning (the next one at least four hours off), as the Mac's
 * "until tomorrow"; off at once. */
static void dnd_set(gboolean on)
{
	g_autofree char *f = dnd_file();
	if (!on) {
		g_unlink(f);
		return;
	}
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	GDateTime *t = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
					     g_date_time_get_day_of_month(now), 6, 0, 0);
	while (g_date_time_to_unix(t) < g_date_time_to_unix(now) + 4 * 3600) {
		GDateTime *n = g_date_time_add_days(t, 1);
		g_date_time_unref(t);
		t = n;
	}
	g_autofree char *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_autofree char *v = g_strdup_printf("%" G_GINT64_FORMAT "\n", g_date_time_to_unix(t));
	g_file_set_contents(f, v, -1, NULL);
	g_date_time_unref(t);
}

static void on_switch(GObject *o, GParamSpec *ps, gpointer u)
{
	(void)ps;
	if (setting)
		return;
	gboolean on = gtk_switch_get_active(GTK_SWITCH(o));
	if (GPOINTER_TO_INT(u))
		dnd_set(on);
	else
		night_set(on);
}

/* ---- The lines about the day ---- */

static void say_date(void)
{
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	static const char *const days[] = {"", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};
	static const char *const months[] = {"", "January", "February", "March", "April", "May", "June", "July", "August",
					     "September", "October", "November", "December"};
	g_autofree char *t = g_strdup_printf("%s,\n%d %s", days[g_date_time_get_day_of_week(now)],
					     g_date_time_get_day_of_month(now), months[g_date_time_get_month(now)]);
	gtk_label_set_text(GTK_LABEL(date_label), t);
}

static void say_weather(void)
{
	const Weather *w = weather_now();
	gtk_widget_set_visible(weather_line, w->have);
	if (!w->have)
		return;
	g_autofree char *n = temp_words(w->now), *hi = temp_words(w->high), *lo = temp_words(w->low);
	g_autofree char *t = w->high > w->now + .4 ? g_strdup_printf("%s now, %s. The high will be %s, and the low %s.",
								     weather_words(w->symbol), n, hi, lo)
						   : g_strdup_printf("%s now, %s. Tonight's low will be %s.", weather_words(w->symbol), n, lo);
	GtkWidget *img = g_object_get_data(G_OBJECT(weather_line), "icon");
	GtkWidget *l = g_object_get_data(G_OBJECT(weather_line), "label");
	gtk_image_set_from_icon_name(GTK_IMAGE(img), weather_icon(w->symbol), GTK_ICON_SIZE_LARGE_TOOLBAR);
	gtk_image_set_pixel_size(GTK_IMAGE(img), 24);
	gtk_label_set_text(GTK_LABEL(l), t);
}

static char *ago_words(gint64 secs)
{
	int m = (int)(secs / 60);
	if (m < 1)
		return g_strdup("just now");
	if (m < 60)
		return g_strdup_printf("%d minute%s ago", m, m == 1 ? "" : "s");
	if (m < 120)
		return g_strdup("over an hour ago");
	return g_strdup_printf("%d hours ago", m / 60);
}

static void say_day(void)
{
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	GString *s = g_string_new("");
	TEvent *next = NULL;
	gboolean earlier = FALSE;
	int allday = 0;
	for (guint i = 0; last_events && i < last_events->len; i++) {
		TEvent *e = last_events->pdata[i];
		if (e->allday) {
			allday++;
			continue;
		}
		if (e->end <= now)
			earlier = TRUE;
		else if (!next)
			next = e;
	}
	if (next) {
		g_autofree char *at = clock_text(next->start, TRUE);
		if (next->start <= now) {
			g_autofree char *ago = ago_words(now - next->start);
			g_string_append_printf(s, "%s on your calendar today is “%s”, and it started %s.",
					       earlier ? "Now" : "The first thing", next->title, ago);
		} else {
			g_string_append_printf(s, "%s on your calendar today is “%s” at %s.",
					       earlier ? "Next" : "The first thing", next->title, at);
		}
	} else if (earlier) {
		g_string_append(s, "That's everything on your calendar for today.");
	} else if (allday) {
		TEvent *e = last_events->pdata[0];
		g_string_append_printf(s, "Today is “%s”.", e->title);
	} else if (last_events) {
		g_string_append(s, "There's nothing on your calendar today.");
	}
	int due = 0, late = 0;
	for (guint i = 0; last_rems && i < last_rems->len; i++) {
		TReminder *r = last_rems->pdata[i];
		if (r->done)
			continue;
		if (r->late)
			late++;
		else
			due++;
	}
	if (due || late) {
		if (s->len)
			g_string_append_c(s, ' ');
		if (due && late)
			g_string_append_printf(s, "You have %d reminder%s due today, and %d late.", due, due == 1 ? "" : "s", late);
		else if (due)
			g_string_append_printf(s, "You have %d reminder%s due today.", due, due == 1 ? "" : "s");
		else
			g_string_append_printf(s, "%d reminder%s late.", late, late == 1 ? " is" : "s are");
	}
	gtk_label_set_text(GTK_LABEL(cal_line), s->str);
	gtk_widget_set_visible(cal_line, s->len > 0);
	g_string_free(s, TRUE);
}

/* ---- Filling it ---- */

static void got_events(GPtrArray *events, gpointer user)
{
	if (GPOINTER_TO_INT(user) != fetch_serial)
		return;                 /* an older question's answer */
	if (last_events)
		g_ptr_array_unref(last_events);
	last_events = g_ptr_array_ref(events);
	widgets_update(events, NULL);
	say_day();
}

static void weather_came(void)
{
	if (!shown)
		return;
	widgets_update(NULL, NULL);
	say_weather();
}

void panel_refresh(void)
{
	setting = TRUE;
	gtk_switch_set_active(GTK_SWITCH(ns_switch), night_on());
	gtk_switch_set_active(GTK_SWITCH(dnd_switch), dnd_on());
	setting = FALSE;
	say_date();
	if (last_rems)
		g_ptr_array_unref(last_rems);
	last_rems = reminders_due();
	weather_update(weather_came);
	widgets_update(NULL, last_rems);
	say_weather();
	say_day();
	events_fetch(got_events, GINT_TO_POINTER(++fetch_serial));
	if (!g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "notes"))
		notes_update();
}

static void build_widgets(void)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(widgets_box));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	widgets_reset();
	for (int i = 0; i < W_COUNT; i++) {
		WidgetKind k = tset.order[i];
		if (tset.shown[k])
			gtk_box_pack_start(GTK_BOX(widgets_box), widget_card(k), FALSE, FALSE, 0);
	}
	gtk_widget_show_all(widgets_box);
	widgets_update(last_events, last_rems);
}

/* ---- Edit: which widgets, their order, their settings ---- */

static void edit_fill(void);

static void on_shown_toggle(GtkToggleButton *b, gpointer u)
{
	tset.shown[GPOINTER_TO_INT(u)] = gtk_toggle_button_get_active(b);
}

static void on_move(GtkButton *b, gpointer u)
{
	int i = GPOINTER_TO_INT(u), dir = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "dir"));
	int j = i + dir;
	if (j < 0 || j >= W_COUNT)
		return;
	WidgetKind t = tset.order[i];
	tset.order[i] = tset.order[j];
	tset.order[j] = t;
	edit_fill();
}

static void on_place(GtkComboBox *c, gpointer u)
{
	(void)u;
	const char *id = gtk_combo_box_get_active_id(c);
	g_free(tset.weather_place);
	tset.weather_place = id && *id ? g_strdup(id) : NULL;
	weather_forget();
	panel_regrab();
}

static void on_units(GtkToggleButton *b, gpointer u)
{
	(void)u;
	tset.fahrenheit = gtk_toggle_button_get_active(b);
}

static void on_city(GtkComboBox *c, gpointer u)
{
	int i = GPOINTER_TO_INT(u);
	const char *id = gtk_combo_box_get_active_id(c);
	if (id) {
		g_free(tset.clocks[i]);
		tset.clocks[i] = g_strdup(id);
	}
	panel_regrab();
}

static void on_popup(GObject *o, GParamSpec *ps, gpointer u)
{
	(void)ps; (void)u;
	gboolean up;
	g_object_get(o, "popup-shown", &up, NULL);
	if (!up)
		panel_regrab();
}

static GtkWidget *place_combo(const char *chosen, gboolean automatic)
{
	GtkWidget *c = gtk_combo_box_text_new();
	if (automatic) {
		g_autofree char *tz = local_tzid();
		g_autofree char *a = g_strdup_printf("Where the clock is (%s)", place_for_zone(tz)->name);
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), "", a);
	}
	for (int i = 0; i < n_places; i++)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), places[i].name, places[i].name);
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), chosen ? chosen : "");
	gtk_combo_box_set_wrap_width(GTK_COMBO_BOX(c), 2);
	g_signal_connect(c, "notify::popup-shown", G_CALLBACK(on_popup), NULL);
	return c;
}

static GtkWidget *edit_label(const char *t, const char *cls)
{
	GtkWidget *l = gtk_label_new(t);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), cls);
	return l;
}

static void edit_fill(void)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(edit_box));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	GtkWidget *body;
	GtkWidget *card = card_new(NULL, "Widgets", &body);
	for (int i = 0; i < W_COUNT; i++) {
		WidgetKind k = tset.order[i];
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
		GtkWidget *chk = gtk_check_button_new_with_label(widget_name(k));
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chk), tset.shown[k]);
		g_signal_connect(chk, "toggled", G_CALLBACK(on_shown_toggle), GINT_TO_POINTER(k));
		gtk_box_pack_start(GTK_BOX(row), chk, TRUE, TRUE, 0);
		static const char *const arrows[2] = {"go-up-symbolic", "go-down-symbolic"};
		for (int d = 1; d >= 0; d--) {         /* (packed from the right: up, then down) */
			GtkWidget *b = gtk_button_new_from_icon_name(arrows[d], GTK_ICON_SIZE_MENU);
			gtk_style_context_add_class(gtk_widget_get_style_context(b), "flat");
			gtk_widget_set_sensitive(b, d ? i < W_COUNT - 1 : i > 0);
			gtk_widget_set_tooltip_text(b, d ? "Move down" : "Move up");
			g_object_set_data(G_OBJECT(b), "dir", GINT_TO_POINTER(d ? 1 : -1));
			g_signal_connect(b, "clicked", G_CALLBACK(on_move), GINT_TO_POINTER(i));
			gtk_box_pack_end(GTK_BOX(row), b, FALSE, FALSE, 0);
		}
		gtk_box_pack_start(GTK_BOX(body), row, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(edit_box), card, FALSE, FALSE, 0);

	card = card_new(NULL, "Weather", &body);
	gtk_box_pack_start(GTK_BOX(body), edit_label("The forecast for", "dim"), FALSE, FALSE, 0);
	GtkWidget *pc = place_combo(tset.weather_place, TRUE);
	g_signal_connect(pc, "changed", G_CALLBACK(on_place), NULL);
	gtk_box_pack_start(GTK_BOX(body), pc, FALSE, FALSE, 0);
	GtkWidget *units = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(units), "linked");
	GtkWidget *c_btn = gtk_radio_button_new_with_label(NULL, "°C");
	GtkWidget *f_btn = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(c_btn), "°F");
	gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(c_btn), FALSE);
	gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(f_btn), FALSE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tset.fahrenheit ? f_btn : c_btn), TRUE);
	g_signal_connect(f_btn, "toggled", G_CALLBACK(on_units), NULL);
	gtk_box_pack_start(GTK_BOX(units), c_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(units), f_btn, FALSE, FALSE, 0);
	gtk_widget_set_halign(units, GTK_ALIGN_START);
	gtk_widget_set_margin_top(units, 4);
	gtk_box_pack_start(GTK_BOX(body), units, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(edit_box), card, FALSE, FALSE, 0);

	card = card_new(NULL, "World Clock", &body);
	for (int i = 0; i < 4; i++) {
		GtkWidget *cc = place_combo(tset.clocks[i], FALSE);
		g_signal_connect(cc, "changed", G_CALLBACK(on_city), GINT_TO_POINTER(i));
		gtk_box_pack_start(GTK_BOX(body), cc, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(edit_box), card, FALSE, FALSE, 0);
	gtk_widget_show_all(edit_box);
}

static void on_edit(GtkButton *b, gpointer u)
{
	(void)u;
	gboolean editing = !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "edit");
	if (editing) {
		tset_save();
		build_widgets();
		weather_update(weather_came);
		say_weather();
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "today");
		gtk_button_set_label(b, "Edit");
	} else {
		edit_fill();
		gtk_stack_set_visible_child_name(GTK_STACK(stack), "edit");
		gtk_button_set_label(b, "Done");
	}
}

/* ---- Tabs ---- */

void panel_tab(int notifications)
{
	if (!win)
		return;
	setting = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(notifications ? tab_notes : tab_today), TRUE);
	setting = FALSE;
	if (notifications)
		notes_update();
	gtk_stack_set_visible_child_name(GTK_STACK(stack), notifications ? "notes" : "today");
	gtk_widget_set_visible(edit_btn, !notifications);
	gtk_button_set_label(GTK_BUTTON(edit_btn), "Edit");
}

static void on_tab(GtkToggleButton *b, gpointer u)
{
	if (setting || !gtk_toggle_button_get_active(b))
		return;
	if (!g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "edit")) {
		tset_save();
		build_widgets();
	}
	panel_tab(GPOINTER_TO_INT(u));
}

/* ---- Drawing ---- */

static gboolean on_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	if (!glass)
		glass = glass_get(px, py, PANEL_W, ph);
	cairo_set_source_surface(cr, glass, 0, 0);
	cairo_paint(cr);
	/* The glass's tint: pale by day (Light), smoky (Dark). */
	if (dark)
		cairo_set_source_rgba(cr, .11, .11, .12, .70);
	else
		cairo_set_source_rgba(cr, .95, .95, .96, .66);
	cairo_paint(cr);
	/* Its left edge. */
	cairo_set_source_rgba(cr, 0, 0, 0, dark ? .5 : .18);
	cairo_rectangle(cr, 0, 0, 1, H);
	cairo_fill(cr);
	(void)W;
	if (first_draw_pending && timing_from) {
		first_draw_pending = FALSE;
		/* (and the wall clock, for a test that asked from outside) */
		g_printerr("g4-today: drawn %d ms after asking; at %" G_GINT64_FORMAT "\n",
			   (int)((g_get_monotonic_time() - timing_from) / 1000), g_get_real_time());
	}
	return FALSE;
}

static void update_dark(void)
{
	GdkRGBA bg;
	if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(win), "theme_bg_color", &bg))
		bg = (GdkRGBA){1, 1, 1, 1};
	dark = 0.299 * bg.red + 0.587 * bg.green + 0.114 * bg.blue < 0.5;
	GtkStyleContext *sc = gtk_widget_get_style_context(win);
	if (dark)
		gtk_style_context_add_class(sc, "dark");
	else
		gtk_style_context_remove_class(sc, "dark");
}

static void on_style(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	gboolean was = dark;
	update_dark();
	if (was != dark)
		gtk_widget_queue_draw(win);
}

/* ---- Showing and hiding ---- */

static void place_panel(void)
{
	GdkDisplay *d = gdk_display_get_default();
	GdkMonitor *m = gdk_display_get_primary_monitor(d);
	if (!m)
		m = gdk_display_get_monitor(d, 0);
	GdkRectangle wa;
	gdk_monitor_get_workarea(m, &wa);
	int npx = wa.x + wa.width - PANEL_W, npy = wa.y, nph = wa.height;
	if (npx != px || npy != py || nph != ph) {
		if (glass)
			cairo_surface_destroy(glass);
		glass = NULL;
	}
	px = npx;
	py = npy;
	ph = nph;
	gtk_widget_set_size_request(win, PANEL_W, ph);
	gtk_window_resize(GTK_WINDOW(win), PANEL_W, ph);
}

static double ease(double t)
{
	return 1 - (1 - t) * (1 - t) * (1 - t);
}

/* Out of sight: hidden, and a standalone g4-today may quit. */
static void gone(void)
{
	gtk_widget_hide(win);
	if (held) {
		held = FALSE;
		g_application_release(G_APPLICATION(app));
	}
}

/* Each frame puts it where it should be by now, so a slow frame (a busy G4) shortens
 * the slide rather than lengthening it. */
static gboolean slide(gpointer u)
{
	(void)u;
	gint64 now = g_get_monotonic_time();
	if (!anim_step)
		anim_from = anim_last = now - FRAME_MS * 1000;
	anim_step++;
	anim_gap = MAX(anim_gap, now - anim_last);
	anim_last = now;
	double t = MIN(1.0, (double)(now - anim_from) / (SLIDE_MS * 1000));
	int off = anim_out ? (int)(PANEL_W * ease(t)) : (int)(PANEL_W * (1 - ease(t)));
	gtk_window_move(GTK_WINDOW(win), px + off, py);
	if (t < 1)
		return G_SOURCE_CONTINUE;
	anim_id = 0;
	if (timing_from && anim_step > 1)
		g_printerr("g4-today: slid %s in %d frames, %d ms; the longest between frames %d ms\n", anim_out ? "out" : "in",
			   anim_step, (int)((now - anim_from) / 1000) - FRAME_MS, (int)(anim_gap / 1000));
	anim_gap = 0;
	if (anim_out)
		gone();
	return G_SOURCE_REMOVE;
}

static gboolean minute_tick(gpointer u)
{
	(void)u;
	say_date();
	say_day();
	widgets_tick();
	return G_SOURCE_CONTINUE;
}

void panel_regrab(void)
{
	if (!shown || !win || !gtk_widget_get_visible(win))
		return;
	GdkWindow *gw = gtk_widget_get_window(win);
	gdk_seat_grab(gdk_display_get_default_seat(gdk_display_get_default()), gw, GDK_SEAT_CAPABILITY_ALL, TRUE,
		      NULL, NULL, NULL, NULL);
}

void panel_show(void)
{
	if (!win)
		panel_build();
	if (shown)
		return;
	shown = TRUE;
	/* (a standalone g4-today runs while the panel's out: held here, let go when it has
	 * slid away; asked again while sliding away, it's still held) */
	if (!keep_running && !held) {
		g_application_hold(G_APPLICATION(app));
		held = TRUE;
	}
	if (anim_id) {
		g_source_remove(anim_id);
		anim_id = 0;
	}
	place_panel();
	if (!built_widgets) {
		tset_load();
		build_widgets();
		built_widgets = TRUE;
	}
	panel_tab(0);
	panel_refresh();
	gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(today_scroll)), 0);
	gboolean animate = !g_getenv("G4_TODAY_NO_SLIDE");
	gtk_window_move(GTK_WINDOW(win), animate ? px + PANEL_W : px, py);
	first_draw_pending = TRUE;
	gtk_widget_show(win);
	panel_regrab();
	gtk_window_present(GTK_WINDOW(win));
	anim_step = 0;
	anim_out = FALSE;
	if (animate)
		anim_id = g_timeout_add(FRAME_MS, slide, NULL);
	tick_id = g_timeout_add_seconds(30, minute_tick, NULL);
}

void panel_hide(void)
{
	if (!shown)
		return;
	shown = FALSE;
	if (!g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(stack)), "edit"))
		tset_save();
	gdk_seat_ungrab(gdk_display_get_default_seat(gdk_display_get_default()));
	if (tick_id) {
		g_source_remove(tick_id);
		tick_id = 0;
	}
	if (anim_id)
		g_source_remove(anim_id);
	anim_step = 0;
	anim_out = TRUE;
	if (g_getenv("G4_TODAY_NO_SLIDE")) {
		anim_id = 0;
		gone();
		return;
	}
	anim_id = g_timeout_add(FRAME_MS, slide, NULL);
}

void panel_toggle(void)
{
	if (shown)
		panel_hide();
	else
		panel_show();
}

static gboolean on_button(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	if (e->x < 0 || e->y < 0 || e->x >= W || e->y >= H) {
		panel_hide();           /* a click outside */
		return TRUE;
	}
	return FALSE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	if (e->keyval == GDK_KEY_Escape) {
		panel_hide();
		return TRUE;
	}
	return FALSE;
}

static gboolean on_grab_broken(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	/* (one of our own popups, a list's, took it: it comes back when that closes) */
	return FALSE;
}

/* ---- Building it ---- */

static const char CSS[] =
	".today-panel { background: transparent; }"
	".today-panel label { color: #1d1d1f; }"
	".today-panel.dark label { color: #ececef; }"
	".today-panel .tabs { margin: 10px 28px 8px; }"
	".today-panel .tabs button { padding: 1px 0; min-height: 20px; border-radius: 0; background: alpha(#ffffff, .55);"
	"  border-color: alpha(#000000, .14); box-shadow: none; }"
	".today-panel .tabs button:first-child { border-radius: 6px 0 0 6px; }"
	".today-panel .tabs button:last-child { border-radius: 0 6px 6px 0; }"
	".today-panel .tabs button:checked { background: alpha(#ffffff, .95); }"
	".today-panel.dark .tabs button { background: alpha(#ffffff, .10); border-color: alpha(#000000, .45); }"
	".today-panel.dark .tabs button:checked { background: alpha(#ffffff, .28); }"
	".today-panel .rule { background: alpha(#000000, .10); min-height: 1px; }"
	".today-panel.dark .rule { background: alpha(#000000, .45); }"
	".today-panel .card { background: alpha(#ffffff, .55); border-radius: 9px; margin: 0 10px 10px; padding-bottom: 8px;"
	"  border: 1px solid alpha(#000000, .05); }"
	".today-panel.dark .card { background: alpha(#3a3a3e, .55); border-color: alpha(#000000, .35); }"
	".today-panel .card-head { padding: 7px 10px 3px; }"
	".today-panel .card-title { font-size: 10.5px; font-weight: 600; letter-spacing: .4px; }"
	".today-panel label.card-title { color: alpha(#1d1d1f, .72); }"
	".today-panel.dark label.card-title { color: alpha(#ececef, .72); }"
	".today-panel .card-body { padding: 2px 12px 0; }"
	".today-panel .switch-row { padding: 6px 10px; }"
	".today-panel .switch-name { font-size: 11px; font-weight: 600; letter-spacing: .3px; }"
	".today-panel .big-date { font-size: 30px; font-weight: 300; margin: 22px 24px 10px 44px; }"
	".today-panel .summary { font-size: 13px; margin: 2px 22px 6px 0; }"
	/* (its scroll bar: thin, and only the thumb) */
	".today-panel scrollbar { background: transparent; border: none; margin-right: 1px; }"
	".today-panel scrollbar slider { min-width: 6px; border: none; border-radius: 3px; background: alpha(#000000, .22); }"
	".today-panel.dark scrollbar slider { background: alpha(#ffffff, .25); }"
	".today-panel .event-title { font-size: 13px; }"
	".today-panel .big-temp { font-size: 30px; font-weight: 300; }"
	".today-panel label.dim, .today-panel label.dim-small { color: alpha(#1d1d1f, .58); font-size: 12px; }"
	".today-panel.dark label.dim, .today-panel.dark label.dim-small { color: alpha(#ececef, .6); }"
	".today-panel label.dim-small { font-size: 11px; }"
	".today-panel label.late { color: #d70015; font-size: 12px; }"
	".today-panel label.credit { font-size: 9.5px; color: alpha(#1d1d1f, .45); margin-top: 4px; }"
	".today-panel.dark label.credit { color: alpha(#ececef, .45); }"
	".today-panel .day-head { margin: 6px 12px 0 18px; }"
	".today-panel .day-title { font-size: 22px; font-weight: 300; }"
	".today-panel .clear-day { padding: 0; min-height: 18px; min-width: 18px; border-radius: 9px; }"
	".today-panel .note-title { font-weight: 600; font-size: 13px; }"
	".today-panel .note-body { font-size: 12.5px; }"
	".today-panel label.none { font-size: 18px; color: alpha(#1d1d1f, .45); }"
	".today-panel.dark label.none { color: alpha(#ececef, .45); }"
	".today-panel .bottom { padding: 8px; }"
	".today-panel scrolledwindow, .today-panel viewport, .today-panel stack { background: transparent; border: none; }";

static GtkWidget *switch_row(const char *icon, const char *name, GtkWidget **sw, int which)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(row), "switch-row");
	GtkWidget *img = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU);
	gtk_image_set_pixel_size(GTK_IMAGE(img), 16);
	gtk_box_pack_start(GTK_BOX(row), img, FALSE, FALSE, 0);
	GtkWidget *l = gtk_label_new(name);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "switch-name");
	gtk_box_pack_start(GTK_BOX(row), l, TRUE, TRUE, 0);
	*sw = gtk_switch_new();
	gtk_widget_set_valign(*sw, GTK_ALIGN_CENTER);
	g_signal_connect(*sw, "notify::active", G_CALLBACK(on_switch), GINT_TO_POINTER(which));
	gtk_box_pack_end(GTK_BOX(row), *sw, FALSE, FALSE, 0);
	return row;
}

void panel_build(void)
{
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);

	win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_window_set_title(GTK_WINDOW(win), "Today");
	/* (not the application's own window: a hidden one would keep a standalone
	 * g4-today running after the panel closes) */
	gtk_widget_set_app_paintable(win, TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "today-panel");
	gtk_widget_add_events(win, GDK_BUTTON_PRESS_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(win, "draw", G_CALLBACK(on_draw), NULL);
	g_signal_connect(win, "button-press-event", G_CALLBACK(on_button), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(win, "grab-broken-event", G_CALLBACK(on_grab_broken), NULL);
	g_signal_connect(win, "style-updated", G_CALLBACK(on_style), NULL);

	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), outer);

	GtkWidget *tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_set_homogeneous(GTK_BOX(tabs), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(tabs), "linked");
	gtk_style_context_add_class(gtk_widget_get_style_context(tabs), "tabs");
	tab_today = gtk_radio_button_new_with_label(NULL, "Today");
	tab_notes = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(tab_today), "Notifications");
	gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(tab_today), FALSE);
	gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(tab_notes), FALSE);
	gtk_widget_set_can_focus(tab_today, FALSE);
	gtk_widget_set_can_focus(tab_notes, FALSE);
	g_signal_connect(tab_today, "toggled", G_CALLBACK(on_tab), GINT_TO_POINTER(0));
	g_signal_connect(tab_notes, "toggled", G_CALLBACK(on_tab), GINT_TO_POINTER(1));
	gtk_box_pack_start(GTK_BOX(tabs), tab_today, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(tabs), tab_notes, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(outer), tabs, FALSE, FALSE, 0);
	GtkWidget *rule = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(rule), "rule");
	gtk_box_pack_start(GTK_BOX(outer), rule, FALSE, FALSE, 0);

	stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);

	/* Today. */
	GtkWidget *today = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_margin_top(today, 10);
	GtkWidget *sbody;
	GtkWidget *switches = card_new(NULL, NULL, &sbody);
	gtk_box_pack_start(GTK_BOX(sbody), switch_row("night-light-symbolic", "NIGHT SHIFT", &ns_switch, 0), FALSE, FALSE, 0);
	GtkWidget *r2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(r2), "rule");
	gtk_box_pack_start(GTK_BOX(sbody), r2, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(sbody), switch_row("notifications-disabled-symbolic", "DO NOT DISTURB", &dnd_switch, 1), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(today), switches, FALSE, FALSE, 0);
	date_label = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(date_label), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(date_label), "big-date");
	gtk_box_pack_start(GTK_BOX(today), date_label, FALSE, FALSE, 0);
	/* The weather's line: its icon in the margin, the words under the date's. */
	weather_line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	GtkWidget *wimg = gtk_image_new();
	gtk_widget_set_valign(wimg, GTK_ALIGN_START);
	gtk_widget_set_size_request(wimg, 24, -1);
	GtkWidget *wl = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(wl), 0);
	gtk_label_set_line_wrap(GTK_LABEL(wl), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(wl), 34);
	gtk_style_context_add_class(gtk_widget_get_style_context(wl), "summary");
	g_object_set_data(G_OBJECT(weather_line), "icon", wimg);
	g_object_set_data(G_OBJECT(weather_line), "label", wl);
	gtk_box_pack_start(GTK_BOX(weather_line), wimg, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(weather_line), wl, TRUE, TRUE, 0);
	gtk_widget_set_margin_start(weather_line, 14);
	gtk_widget_set_margin_bottom(weather_line, 8);
	gtk_box_pack_start(GTK_BOX(today), weather_line, FALSE, FALSE, 0);
	cal_line = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(cal_line), 0);
	gtk_label_set_line_wrap(GTK_LABEL(cal_line), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(cal_line), 36);
	gtk_style_context_add_class(gtk_widget_get_style_context(cal_line), "summary");
	gtk_widget_set_margin_start(cal_line, 44);
	gtk_widget_set_margin_bottom(cal_line, 14);
	gtk_box_pack_start(GTK_BOX(today), cal_line, FALSE, FALSE, 0);
	widgets_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(today), widgets_box, FALSE, FALSE, 0);
	today_scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(today_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(today_scroll), today);
	gtk_stack_add_named(GTK_STACK(stack), today_scroll, "today");
	gtk_stack_add_named(GTK_STACK(stack), notes_view(), "notes");
	GtkWidget *edit_scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(edit_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	edit_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_margin_top(edit_box, 10);
	gtk_container_add(GTK_CONTAINER(edit_scroll), edit_box);
	gtk_stack_add_named(GTK_STACK(stack), edit_scroll, "edit");
	gtk_box_pack_start(GTK_BOX(outer), stack, TRUE, TRUE, 0);

	bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(bottom), "bottom");
	edit_btn = gtk_button_new_with_label("Edit");
	gtk_widget_set_can_focus(edit_btn, FALSE);
	g_signal_connect(edit_btn, "clicked", G_CALLBACK(on_edit), NULL);
	gtk_box_set_center_widget(GTK_BOX(bottom), edit_btn);
	gtk_box_pack_end(GTK_BOX(outer), bottom, FALSE, FALSE, 0);

	gtk_widget_realize(win);
	update_dark();
	gtk_widget_show_all(outer);
	/* Ready before it's asked for: its cards, and its glass (read from the cache, or
	 * made once and kept there). */
	tset_load();
	build_widgets();
	built_widgets = TRUE;
	place_panel();
	if (!glass)
		glass = glass_get(px, py, PANEL_W, ph);
}
