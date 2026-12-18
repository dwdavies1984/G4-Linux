/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Date & Time: the time zone (G4 Linux starts in Pacific/Auckland), setting the clock
 * from the network (chronyd, at start-up and now) or by hand, and a 24-hour clock.
 *
 *   The time zone     /etc/timezone and /etc/localtime, as g4-setup --timezone sets them:
 *                     the helper's "timezone", with an administrator's password.
 *   Network time      chronyd in the default runlevel and running, or neither: the
 *                     helper's "network-time on|off".
 *   By hand           the helper's "set-time SECONDS" (the system clock and the Mac's
 *                     own), only while network time is off.
 *   The clock         ~/.config/g4linux/clock, for the menu bar's clock (told with
 *                     g4-shell --open clock), as Catalina's Clock tab: show-clock=yes,
 *                     show-weekday=yes, show-date=no, 24-hour=no, flash-separators=no
 *                     ("Thu 9:46 AM"). */
#define _GNU_SOURCE
#include "settings.h"

#include <string.h>
#include <unistd.h>

static GtkWidget *time_label, *date_label, *zone_label, *ntp_switch, *manual_row, *clock_switch, *region_combo, *city_combo;
static GPtrArray *zones;            /* "Pacific/Auckland", sorted */
static char *zone;                  /* this Mac's */
static GTimeZone *tz;
static guint tick_timer;
static gboolean filling;

/* The menu bar clock's options: their keys, defaults and switches (24-hour's is
 * clock_switch). */
static const struct { const char *key, *label; gboolean on; } clock_opts[] = {
	{"show-clock", "Show the date and time in the menu bar", TRUE},
	{"show-weekday", "Show the day of the week", TRUE},
	{"show-date", "Show the date", FALSE},
	{"flash-separators", "Flash the time separators", FALSE},
};
static GtkWidget *clock_opt_switch[G_N_ELEMENTS(clock_opts)], *clock_preview;

static gboolean clock_opt(const char *key, gboolean fallback)
{
	g_autofree char *f = config_path("clock");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	return kv_get_bool(kv, key, fallback);
}

static gboolean clock_24(void) { return clock_opt("24-hour", FALSE); }

/* What the menu bar shows, as g4-shell makes it. */
static void clock_preview_update(GDateTime *now)
{
	if (!clock_preview)
		return;
	if (!clock_opt("show-clock", TRUE)) {
		gtk_label_set_text(GTK_LABEL(clock_preview), "The menu bar shows no clock.");
		return;
	}
	g_autofree char *fmt = g_strconcat(clock_opt("show-weekday", TRUE) ? "%a " : "", clock_opt("show-date", FALSE) ? "%-d %b " : "",
					   clock_24() ? "%H:%M" : "%-I:%M %p", NULL);
	g_autofree char *t = g_date_time_format(now, fmt);
	g_autofree char *say = g_strdup_printf("The menu bar shows: %s", t);
	gtk_label_set_text(GTK_LABEL(clock_preview), say);
}

/* ---- This Mac's zone, and the zones there are ---- */

static char *read_zone(void)
{
	g_autofree char *lt = sys_path("/etc/localtime");
	g_autofree char *link = g_file_read_link(lt, NULL);
	const char *z = link ? strstr(link, "zoneinfo/") : NULL;
	if (z)
		return g_strdup(z + strlen("zoneinfo/"));
	g_autofree char *tf = sys_path("/etc/timezone"), *text = NULL;
	if (g_file_get_contents(tf, &text, NULL, NULL) && *g_strstrip(text))
		return g_strdup(text);
	return g_strdup("UTC");
}

/* (g_ptr_array_sort hands over pointers to the strings.) */
static int by_name(gconstpointer a, gconstpointer b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void read_zones(void)
{
	zones = g_ptr_array_new_with_free_func(g_free);
	const char *tabs[] = {"/usr/share/zoneinfo/zone1970.tab", "/usr/share/zoneinfo/zone.tab"};
	for (guint t = 0; t < G_N_ELEMENTS(tabs) && !zones->len; t++) {
		g_autofree char *f = sys_path(tabs[t]), *text = NULL;
		if (!g_file_get_contents(f, &text, NULL, NULL))
			continue;
		g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
		for (char **l = lines; *l; l++) {
			if (**l == '#' || !**l)
				continue;
			g_auto(GStrv) cols = g_strsplit(*l, "\t", 4);
			if (g_strv_length(cols) >= 3 && strchr(cols[2], '/'))
				g_ptr_array_add(zones, g_strdup(cols[2]));
		}
	}
	g_ptr_array_add(zones, g_strdup("UTC"));
	g_ptr_array_sort(zones, by_name);
	g_autofree char *mine = read_zone();
	if (!g_ptr_array_find_with_equal_func(zones, mine, g_str_equal, NULL))
		g_ptr_array_add(zones, g_steal_pointer(&mine));
}

static char *region_of(const char *z)
{
	const char *slash = strchr(z, '/');
	return slash ? g_strndup(z, slash - z) : g_strdup(z);
}

/* "America/Argentina/Buenos_Aires" -> "Argentina › Buenos Aires" */
static char *city_of(const char *z)
{
	const char *slash = strchr(z, '/');
	if (!slash)
		return g_strdup("Coordinated Universal Time");
	g_autofree char *rest = g_strdup(slash + 1);
	g_strdelimit(rest, "_", ' ');
	g_auto(GStrv) parts = g_strsplit(rest, "/", -1);
	return g_strjoinv(" › ", parts);
}

static void fill_cities(const char *region, const char *active)
{
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(city_combo));
	for (guint i = 0; i < zones->len; i++) {
		const char *z = zones->pdata[i];
		g_autofree char *r = region_of(z), *c = city_of(z);
		if (!strcmp(r, region))
			gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(city_combo), z, c);
	}
	if (!active || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(city_combo), active))
		gtk_combo_box_set_active(GTK_COMBO_BOX(city_combo), -1);
}

/* ---- The clock ---- */

static gboolean tick(gpointer u)
{
	(void)u;
	if (!tz)
		tz = g_time_zone_new_identifier(zone);
	if (!tz)
		tz = g_time_zone_new_utc();
	g_autoptr(GDateTime) now = g_date_time_new_now(tz);
	g_autofree char *t = g_date_time_format(now, clock_24() ? "%H:%M:%S" : "%-I:%M:%S %p");
	g_autofree char *d = g_date_time_format(now, "%A %-d %B %Y");
	g_autofree char *abbr = g_date_time_format(now, "%Z");
	int offset = (int)(g_date_time_get_utc_offset(now) / G_TIME_SPAN_MINUTE);
	g_autofree char *city = city_of(zone);
	g_autofree char *z = offset % 60 ? g_strdup_printf("%s (%s, UTC%+d:%02d)", city, abbr, offset / 60, abs(offset % 60))
				       : g_strdup_printf("%s (%s, UTC%+d)", city, abbr, offset / 60);
	gtk_label_set_text(GTK_LABEL(time_label), t);
	gtk_label_set_text(GTK_LABEL(date_label), d);
	gtk_label_set_text(GTK_LABEL(zone_label), z);
	clock_preview_update(now);
	return G_SOURCE_CONTINUE;
}

/* ---- Network time ---- */

static gboolean ntp_on(void)
{
	g_autofree char *f = sys_path("/etc/runlevels/default/chronyd");
	return g_file_test(f, G_FILE_TEST_EXISTS);
}

static void fill_ntp(void)
{
	filling = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ntp_switch), ntp_on());
	row_set_visible(manual_row, !ntp_on());
	filling = FALSE;
}

static void on_ntp_done(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	if (!ok && error)
		message("Network time couldn't be changed.", error);
	fill_ntp();
}

static void on_ntp(GObject *o, GParamSpec *ps, gpointer u)
{
	(void)ps; (void)u;
	if (filling)
		return;
	const char *args[] = {"date-time", "network-time", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(o)) ? "on" : "off", NULL};
	run_helper(args, NULL, on_ntp_done, NULL);
}

static void on_set_done(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	if (!ok && error)
		message("The date and time couldn't be set.", error);
	tick(NULL);
}

/* Setting the clock by hand: a calendar and the time of day, in this Mac's zone. */
static void on_set_time(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	GtkWidget *d = gtk_dialog_new_with_buttons("Set Date & Time", GTK_WINDOW(settings_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "Set", GTK_RESPONSE_OK, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	g_object_set(area, "margin", 16, "spacing", 10, NULL);
	g_autoptr(GDateTime) now = g_date_time_new_now(tz);
	GtkWidget *cal = gtk_calendar_new();
	gtk_calendar_select_month(GTK_CALENDAR(cal), (guint)g_date_time_get_month(now) - 1, (guint)g_date_time_get_year(now));
	gtk_calendar_select_day(GTK_CALENDAR(cal), (guint)g_date_time_get_day_of_month(now));
	gtk_box_pack_start(GTK_BOX(area), cal, FALSE, FALSE, 0);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *h = gtk_spin_button_new_with_range(0, 23, 1), *m = gtk_spin_button_new_with_range(0, 59, 1);
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(h), g_date_time_get_hour(now));
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(m), g_date_time_get_minute(now));
	gtk_spin_button_set_wrap(GTK_SPIN_BUTTON(h), TRUE);
	gtk_spin_button_set_wrap(GTK_SPIN_BUTTON(m), TRUE);
	gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Time (24-hour):"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), h, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), gtk_label_new(":"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), m, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(area), row, FALSE, FALSE, 0);
	gtk_widget_show_all(d);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
		guint y, mo, day;
		gtk_calendar_get_date(GTK_CALENDAR(cal), &y, &mo, &day);
		g_autoptr(GDateTime) t = g_date_time_new(tz, (int)y, (int)mo + 1, (int)day, gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(h)),
							  gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(m)), 0);
		if (t) {
			char secs[24];
			g_snprintf(secs, sizeof secs, "%" G_GINT64_FORMAT, g_date_time_to_unix(t));
			const char *args[] = {"date-time", "set-time", secs, NULL};
			run_helper(args, NULL, on_set_done, NULL);
		}
	}
	gtk_widget_destroy(d);
}

/* ---- The zone ---- */

static void on_zone_done(gboolean ok, const char *error, gpointer u)
{
	char *want = u;
	if (ok) {
		g_free(zone);
		zone = g_strdup(want);
		g_clear_pointer(&tz, g_time_zone_unref);
		shell_open("clock");        /* the menu bar's clock, in the new zone */
		tick(NULL);
	} else {
		if (error)
			message("The time zone couldn't be changed.", error);
		/* The menus back to the zone this Mac has (not while someone is choosing again). */
		datetime_shown();
	}
	g_free(want);
}

/* Once the choice rests: arrowing through the cities shouldn't change the zone (and
 * ask for a password) at each one on the way. */
static guint city_timer;
static gboolean city_apply(gpointer u)
{
	(void)u;
	city_timer = 0;
	const char *z = gtk_combo_box_get_active_id(GTK_COMBO_BOX(city_combo));
	if (!z || !strcmp(z, zone))
		return G_SOURCE_REMOVE;
	const char *args[] = {"date-time", "timezone", z, NULL};
	run_helper(args, NULL, on_zone_done, g_strdup(z));
	return G_SOURCE_REMOVE;
}

static void on_city(GtkComboBox *c, gpointer u)
{
	(void)c; (void)u;
	if (filling)
		return;
	if (city_timer)
		g_source_remove(city_timer);
	city_timer = g_timeout_add(700, city_apply, NULL);
}

static void on_region(GtkComboBox *c, gpointer u)
{
	(void)u;
	if (filling)
		return;
	const char *r = gtk_combo_box_get_active_id(c);
	if (!r)
		return;
	filling = TRUE;
	g_autofree char *mine = region_of(zone);
	fill_cities(r, !strcmp(mine, r) ? zone : NULL);
	filling = FALSE;
	/* UTC has no cities: choosing it is choosing it. */
	if (!strcmp(r, "UTC"))
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(city_combo), "UTC");
}

static void on_24(GObject *o, GParamSpec *ps, gpointer u)
{
	(void)ps; (void)u;
	if (filling)
		return;
	g_autofree char *f = config_path("clock");
	g_autoptr(KvFile) kv = kv_load(f, "# The menu bar's clock, from System Settings.\n");
	kv_set_bool(kv, "24-hour", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(o)));
	kv_save(kv);
	shell_open("clock");
	tick(NULL);
}

/* Without the clock, its other options don't apply. */
static void clock_opts_sensitive(void)
{
	gboolean shown = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(clock_opt_switch[0]));
	for (guint i = 1; i < G_N_ELEMENTS(clock_opts); i++)
		gtk_widget_set_sensitive(clock_opt_switch[i], shown);
	gtk_widget_set_sensitive(clock_switch, shown);
}

static void on_clock_opt(GObject *o, GParamSpec *ps, gpointer key)
{
	(void)ps;
	if (filling)
		return;
	g_autofree char *f = config_path("clock");
	g_autoptr(KvFile) kv = kv_load(f, "# The menu bar's clock, from System Settings.\n");
	kv_set_bool(kv, key, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(o)));
	kv_save(kv);
	shell_open("clock");
	clock_opts_sensitive();
	tick(NULL);
}

void datetime_shown(void)
{
	g_free(zone);
	zone = read_zone();
	g_clear_pointer(&tz, g_time_zone_unref);
	filling = TRUE;
	g_autofree char *region = region_of(zone);
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(region_combo), region);
	fill_cities(region, zone);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(clock_switch), clock_24());
	for (guint i = 0; i < G_N_ELEMENTS(clock_opts); i++)
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(clock_opt_switch[i]), clock_opt(clock_opts[i].key, clock_opts[i].on));
	clock_opts_sensitive();
	filling = FALSE;
	fill_ntp();
	tick(NULL);
	if (!tick_timer)
		tick_timer = g_timeout_add_seconds(1, tick, NULL);
}

void datetime_hidden(void)
{
	if (tick_timer)
		g_source_remove(tick_timer);
	tick_timer = 0;
}

GtkWidget *datetime_build(void)
{
	GtkWidget *page = page_new();
	zone = read_zone();
	read_zones();

	GtkWidget *g = group_new(page, NULL);
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	time_label = gtk_label_new("");
	gtk_style_context_add_class(gtk_widget_get_style_context(time_label), "g4s-huge");
	date_label = gtk_label_new("");
	gtk_style_context_add_class(gtk_widget_get_style_context(date_label), "g4s-big");
	zone_label = note_new("");
	gtk_label_set_xalign(GTK_LABEL(zone_label), .5);
	gtk_box_pack_start(GTK_BOX(col), time_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), date_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), zone_label, FALSE, FALSE, 0);
	group_add(g, col);

	g = group_new(page, "Date & Time");
	ntp_switch = switch_new(FALSE, G_CALLBACK(on_ntp), NULL);
	group_row(g, "Set the date and time automatically", ntp_switch);
	GtkWidget *set = gtk_button_new_with_label("Set…");
	g_signal_connect(set, "clicked", G_CALLBACK(on_set_time), NULL);
	manual_row = group_row(g, "Date and time", set);
	row_note(page, "Automatically: from time servers on the internet (chrony), each time the Mac starts and every so often after.");

	/* The menu bar's clock: Catalina's Clock tab. */
	g = group_new(page, "Clock");
	clock_switch = switch_new(FALSE, G_CALLBACK(on_24), NULL);
	for (guint i = 0; i < G_N_ELEMENTS(clock_opts); i++) {
		clock_opt_switch[i] = switch_new(clock_opts[i].on, G_CALLBACK(on_clock_opt), (gpointer)clock_opts[i].key);
		group_row(g, clock_opts[i].label, clock_opt_switch[i]);
		if (i == 2)
			group_row(g, "Use a 24-hour clock", clock_switch);
	}
	clock_preview = row_note(page, "");

	g = group_new(page, "Time Zone");
	region_combo = gtk_combo_box_text_new();
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (guint i = 0; i < zones->len; i++) {
		char *r = region_of(zones->pdata[i]);
		if (g_hash_table_add(seen, r))
			gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(region_combo), r, r);
	}
	g_signal_connect(region_combo, "changed", G_CALLBACK(on_region), NULL);
	group_row(g, "Region", region_combo);
	city_combo = gtk_combo_box_text_new();
	g_signal_connect(city_combo, "changed", G_CALLBACK(on_city), NULL);
	group_row(g, "Closest city", city_combo);
	row_note(page, "Changing the date, time or time zone needs an administrator's password: the lock below asks for it once.");
	gtk_widget_show_all(page);
	datetime_shown();
	return page;
}
