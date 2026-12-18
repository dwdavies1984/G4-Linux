/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Calendar's settings window, as Catalina's: General, Accounts, Alerts and Advanced
 * along the top. Changes take effect at once. */
#include "cal.h"

#include <stdlib.h>
#include <string.h>

static GtkWidget *prefs, *pages;

static GtkWidget *row_label(const char *t)
{
	GtkWidget *l = gtk_label_new(t);
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	return l;
}

static GtkWidget *form(void)
{
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 10);
	gtk_grid_set_column_spacing(GTK_GRID(g), 12);
	gtk_container_set_border_width(GTK_CONTAINER(g), 22);
	gtk_widget_set_halign(g, GTK_ALIGN_CENTER);
	return g;
}

static void changed(void)
{
	settings_save();
	window_refresh();
}

/* ---- General ---- */

static void on_days(GtkComboBox *c, gpointer u) { (void)u; settings.days = gtk_combo_box_get_active(c) == 0 ? 7 : 5; changed(); }
static void on_week_start(GtkComboBox *c, gpointer u) { (void)u; settings.week_start = gtk_combo_box_get_active(c) - 1; changed(); }
static void on_day_start(GtkComboBox *c, gpointer u) { (void)u; settings.day_start = gtk_combo_box_get_active(c); changed(); }
static void on_day_end(GtkComboBox *c, gpointer u) { (void)u; settings.day_end = gtk_combo_box_get_active(c) + 1; changed(); }
static void on_hours(GtkSpinButton *s, gpointer u) { (void)u; settings.hours_shown = gtk_spin_button_get_value_as_int(s); changed(); }

static void on_default(GtkComboBox *c, gpointer u)
{
	(void)u;
	g_free(settings.default_cal);
	const char *id = gtk_combo_box_get_active_id(c);
	settings.default_cal = id && *id ? g_strdup(id) : NULL;
	changed();
}

static void on_birthdays(GtkToggleButton *b, gpointer u)
{
	(void)u;
	settings.birthdays = gtk_toggle_button_get_active(b);
	Calendar *c = store_find_id("birthdays");
	if (c) {
		c->visible = settings.birthdays;
		if (c->visible)
			g_hash_table_remove(settings.hidden, c->id);
		else
			g_hash_table_add(settings.hidden, g_strdup(c->id));
	}
	changed();
	window_reload_calendars();
}

static GtkWidget *hour_combo(int from, int to, int active)
{
	GtkWidget *c = gtk_combo_box_text_new();
	for (int h = from; h <= to; h++) {
		g_autofree char *t = h == 24 ? g_strdup(use_24h() ? "24:00" : "Midnight") : fmt_hour(h);
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c), t);
	}
	gtk_combo_box_set_active(GTK_COMBO_BOX(c), active - from);
	return c;
}

static GtkWidget *general_page(void)
{
	GtkWidget *g = form();
	int y = 0;
	GtkWidget *days = gtk_combo_box_text_new();
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(days), "7");
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(days), "5 (Monday to Friday)");
	gtk_combo_box_set_active(GTK_COMBO_BOX(days), settings.days == 5);
	g_signal_connect(days, "changed", G_CALLBACK(on_days), NULL);
	gtk_grid_attach(GTK_GRID(g), row_label("Days per week:"), 0, y, 1, 1);
	gtk_grid_attach(GTK_GRID(g), days, 1, y++, 1, 1);

	GtkWidget *ws = gtk_combo_box_text_new();
	/* (the region's day: first_weekday() with the setting set aside) */
	int keep = settings.week_start;
	settings.week_start = -1;
	g_autofree char *loc = g_strdup_printf("As the region says (%s)", day_name(first_weekday()));
	settings.week_start = keep;
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ws), loc);
	for (int i = 0; i < 7; i++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(ws), day_name(i));
	gtk_combo_box_set_active(GTK_COMBO_BOX(ws), settings.week_start + 1);
	g_signal_connect(ws, "changed", G_CALLBACK(on_week_start), NULL);
	gtk_grid_attach(GTK_GRID(g), row_label("Start week on:"), 0, y, 1, 1);
	gtk_grid_attach(GTK_GRID(g), ws, 1, y++, 1, 1);

	GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_grid_attach(GTK_GRID(g), sep, 0, y++, 2, 1);

	GtkWidget *ds = hour_combo(0, 23, settings.day_start);
	g_signal_connect(ds, "changed", G_CALLBACK(on_day_start), NULL);
	gtk_grid_attach(GTK_GRID(g), row_label("Day starts at:"), 0, y, 1, 1);
	gtk_grid_attach(GTK_GRID(g), ds, 1, y++, 1, 1);
	GtkWidget *de = hour_combo(1, 24, settings.day_end);
	g_signal_connect(de, "changed", G_CALLBACK(on_day_end), NULL);
	gtk_grid_attach(GTK_GRID(g), row_label("Day ends at:"), 0, y, 1, 1);
	gtk_grid_attach(GTK_GRID(g), de, 1, y++, 1, 1);
	GtkWidget *hb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *hours = gtk_spin_button_new_with_range(6, 24, 1);
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(hours), settings.hours_shown);
	g_signal_connect(hours, "value-changed", G_CALLBACK(on_hours), NULL);
	gtk_box_pack_start(GTK_BOX(hb), hours, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(hb), gtk_label_new("hours at a time"), FALSE, FALSE, 0);
	gtk_grid_attach(GTK_GRID(g), row_label("Show:"), 0, y, 1, 1);
	gtk_grid_attach(GTK_GRID(g), hb, 1, y++, 1, 1);

	sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_grid_attach(GTK_GRID(g), sep, 0, y++, 2, 1);
	GtkWidget *dc = gtk_combo_box_text_new();
	gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(dc), "", "The calendar selected");
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (calendar_writable(c))
			gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(dc), c->id, c->name);
	}
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(dc), settings.default_cal ? settings.default_cal : "");
	if (gtk_combo_box_get_active(GTK_COMBO_BOX(dc)) < 0)
		gtk_combo_box_set_active(GTK_COMBO_BOX(dc), 0);
	g_signal_connect(dc, "changed", G_CALLBACK(on_default), NULL);
	gtk_grid_attach(GTK_GRID(g), row_label("Default calendar:"), 0, y, 1, 1);
	gtk_grid_attach(GTK_GRID(g), dc, 1, y++, 1, 1);
	GtkWidget *bd = gtk_check_button_new_with_label("Show the Birthdays calendar");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bd), settings.birthdays);
	g_signal_connect(bd, "toggled", G_CALLBACK(on_birthdays), NULL);
	gtk_grid_attach(GTK_GRID(g), bd, 1, y++, 1, 1);
	return g;
}

/* ---- Accounts ---- */

static void accounts_changed(const char *id, gpointer u)
{
	(void)id; (void)u;
	store_rescan();
	window_reload_calendars();
	window_refresh();
	window_sync(TRUE);
}

/* ---- Alerts ---- */

static const int ev_alerts[] = {-1, 0, 5, 10, 15, 30, 60, 120, 1440};
static const int day_alerts[] = {-1, -540, 900, 2340, 9540};

static void on_alert(GtkComboBox *c, gpointer u)
{
	int *target = u;
	const char *id = gtk_combo_box_get_active_id(c);
	*target = id ? atoi(id) : -1;
	settings_save();
}

static GtkWidget *alert_combo(const int *list, int n, int *target, gboolean allday)
{
	GtkWidget *c = gtk_combo_box_text_new();
	for (int i = 0; i < n; i++) {
		char id[16];
		g_snprintf(id, sizeof id, "%d", list[i]);
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), id, alert_words(list[i], allday));
	}
	char id[16];
	g_snprintf(id, sizeof id, "%d", *target);
	if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), id))
		gtk_combo_box_set_active(GTK_COMBO_BOX(c), 0);
	g_signal_connect(c, "changed", G_CALLBACK(on_alert), target);
	return c;
}

static GtkWidget *alerts_page(void)
{
	GtkWidget *g = form();
	gtk_grid_attach(GTK_GRID(g), row_label("Events:"), 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), alert_combo(ev_alerts, G_N_ELEMENTS(ev_alerts), &settings.alert_event, FALSE), 1, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), row_label("All-day events:"), 0, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), alert_combo(day_alerts, G_N_ELEMENTS(day_alerts), &settings.alert_allday, TRUE), 1, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), row_label("Birthdays:"), 0, 2, 1, 1);
	gtk_grid_attach(GTK_GRID(g), alert_combo(day_alerts, G_N_ELEMENTS(day_alerts), &settings.alert_birthday, TRUE), 1, 2, 1, 1);
	GtkWidget *note = gtk_label_new("These are for new events. Alerts come as notifications at the top right of the "
					"screen, from Calendar's helper that starts when you log in, so they come "
					"whether or not Calendar is open.");
	gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(note), 50);
	gtk_label_set_xalign(GTK_LABEL(note), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	gtk_grid_attach(GTK_GRID(g), note, 0, 3, 2, 1);
	return g;
}

/* ---- Advanced ---- */

static void on_zone(GtkComboBox *c, gpointer u)
{
	(void)u;
	const char *id = gtk_combo_box_get_active_id(c);
	g_free(settings.tz);
	settings.tz = id && *id ? g_strdup(id) : NULL;
	settings_save();
	time_init();
	window_reload_all();
}

static void on_weeknums(GtkToggleButton *b, gpointer u) { (void)u; settings.week_numbers = gtk_toggle_button_get_active(b); changed(); }
static void on_clock(GtkComboBox *c, gpointer u) { (void)u; settings.time24 = gtk_combo_box_get_active(c) - 1; changed(); }

static gint str_order(gconstpointer a, gconstpointer b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static GtkWidget *zone_combo(void)
{
	GtkWidget *c = gtk_combo_box_text_new();
	g_autofree char *sys = system_tzid();
	g_autofree char *first = g_strdup_printf("The system's (%s)", sys);
	gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), "", first);
	/* Every zone in the system's list of them. */
	g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *tab = NULL;
	const char *dir = g_getenv("TZDIR");
	g_autofree char *path = g_build_filename(dir ? dir : "/usr/share/zoneinfo", "zone1970.tab", NULL);
	if (g_file_get_contents(path, &tab, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(tab, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			if (lines[i][0] == '#' || !*lines[i])
				continue;
			g_auto(GStrv) f = g_strsplit(lines[i], "\t", 4);
			if (g_strv_length(f) >= 3)
				g_ptr_array_add(names, g_strdup(f[2]));
		}
	}
	if (!names->len)
		g_ptr_array_add(names, g_strdup("Pacific/Auckland"));
	g_ptr_array_add(names, g_strdup("UTC"));
	g_ptr_array_sort(names, str_order);
	for (guint i = 0; i < names->len; i++)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(c), names->pdata[i], names->pdata[i]);
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), settings.tz ? settings.tz : "");
	if (gtk_combo_box_get_active(GTK_COMBO_BOX(c)) < 0)
		gtk_combo_box_set_active(GTK_COMBO_BOX(c), 0);
	gtk_combo_box_set_wrap_width(GTK_COMBO_BOX(c), 3);
	g_signal_connect(c, "changed", G_CALLBACK(on_zone), NULL);
	return c;
}

static GtkWidget *advanced_page(void)
{
	GtkWidget *g = form();
	gtk_grid_attach(GTK_GRID(g), row_label("Show times in:"), 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), zone_combo(), 1, 0, 1, 1);
	GtkWidget *clock = gtk_combo_box_text_new();
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(clock), "As System Settings says");
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(clock), "12-hour (9:30 pm)");
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(clock), "24-hour (21:30)");
	gtk_combo_box_set_active(GTK_COMBO_BOX(clock), settings.time24 + 1);
	g_signal_connect(clock, "changed", G_CALLBACK(on_clock), NULL);
	gtk_grid_attach(GTK_GRID(g), row_label("Clock:"), 0, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), clock, 1, 1, 1, 1);
	GtkWidget *wn = gtk_check_button_new_with_label("Show week numbers");
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(wn), settings.week_numbers);
	g_signal_connect(wn, "toggled", G_CALLBACK(on_weeknums), NULL);
	gtk_grid_attach(GTK_GRID(g), wn, 1, 2, 1, 1);
	GtkWidget *note = gtk_label_new("Each event keeps its own time zone: one made in Sydney at 9 am shows at "
					"11 am here (or noon, while New Zealand keeps daylight time).");
	gtk_label_set_line_wrap(GTK_LABEL(note), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(note), 50);
	gtk_label_set_xalign(GTK_LABEL(note), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	gtk_grid_attach(GTK_GRID(g), note, 0, 3, 2, 1);
	return g;
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	prefs = NULL;
}

void prefs_open(GtkWindow *parent, int page)
{
	static const char *const names[] = {"general", "accounts", "alerts", "advanced"};
	if (prefs) {
		gtk_stack_set_visible_child_name(GTK_STACK(pages), names[CLAMP(page, 0, 3)]);
		gtk_window_present(GTK_WINDOW(prefs));
		return;
	}
	prefs = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(prefs), "Calendar Settings");
	gtk_window_set_transient_for(GTK_WINDOW(prefs), parent);
	gtk_window_set_destroy_with_parent(GTK_WINDOW(prefs), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(prefs), FALSE);
	gtk_window_set_type_hint(GTK_WINDOW(prefs), GDK_WINDOW_TYPE_HINT_DIALOG);
	g_signal_connect(prefs, "destroy", G_CALLBACK(on_destroy), NULL);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	pages = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(pages), GTK_STACK_TRANSITION_TYPE_NONE);
	gtk_stack_set_vhomogeneous(GTK_STACK(pages), FALSE);
	gtk_stack_set_hhomogeneous(GTK_STACK(pages), TRUE);
	gtk_stack_add_titled(GTK_STACK(pages), general_page(), "general", "General");
	gtk_stack_add_titled(GTK_STACK(pages), accounts_pane_new(DAV_CALDAV, accounts_changed, NULL), "accounts", "Accounts");
	gtk_stack_add_titled(GTK_STACK(pages), alerts_page(), "alerts", "Alerts");
	gtk_stack_add_titled(GTK_STACK(pages), advanced_page(), "advanced", "Advanced");
	GtkWidget *sw = gtk_stack_switcher_new();
	gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(sw), GTK_STACK(pages));
	gtk_widget_set_halign(sw, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_top(sw, 10);
	gtk_widget_set_margin_bottom(sw, 4);
	gtk_box_pack_start(GTK_BOX(box), sw, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 4);
	gtk_box_pack_start(GTK_BOX(box), pages, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(prefs), box);
	gtk_widget_show_all(prefs);
	gtk_stack_set_visible_child_name(GTK_STACK(pages), names[CLAMP(page, 0, 3)]);
	gtk_window_present(GTK_WINDOW(prefs));
}
