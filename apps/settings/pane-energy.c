/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Energy Saver: how fast the processor and graphics run, on the power adapter and on
 * the battery (the menu bar's Energy Saver: /etc/g4linux/energy, changed through
 * `pkexec /usr/bin/g4-power --set`, which needs no password for the person at the
 * Mac), and when the display turns off and the password is asked for (g4-lock's
 * display-sleep and require-password, in ~/.config/g4linux/lock). And, as Catalina's,
 * the battery in the menu bar: ~/.config/g4linux/menubar's battery= and
 * battery-percentage= (the battery's own menu has Show Percentage too), told to g4-shell
 * with g4-shell --open menubar. */
#define _GNU_SOURCE
#include "settings.h"

#include <string.h>

static const char *modes[] = {"highest", "automatic", "reduced"};
static const char *mode_names[] = {"Highest", "Automatic", "Reduced"};
static const char *mode_says[] = {"Full speed, always: the processor and graphics at their fastest.",
				  "Fast when busy, cool and quiet when not.",
				  "Slowest and coolest: the battery lasts longest."};

static GtkWidget *radios[2][3], *status, *service_note, *sleep_scale, *sleep_value, *pass_combo;
static GtkWidget *battery_switch, *percent_switch;
static gboolean filling;
static guint status_timer;

/* Display sleep's stops, in minutes (0: never), as the Mac's slider has them. */
static const int sleeps[] = {1, 2, 3, 5, 10, 15, 20, 30, 45, 60, 90, 120, 180, 0};

/* ---- The processor ---- */

static void read_modes(int *adapter, int *battery)
{
	*adapter = *battery = 1;
	g_autofree char *f = sys_path("/etc/g4linux/energy");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	for (int k = 0; k < 2; k++) {
		const char *v = kv_get(kv, k ? "battery" : "adapter");
		for (int i = 0; v && i < 3; i++)
			if (!strcmp(v, modes[i]))
				*(k ? battery : adapter) = i;
	}
}

static void fill_modes(void)
{
	int m[2];
	read_modes(&m[0], &m[1]);
	filling = TRUE;
	for (int k = 0; k < 2; k++)
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(radios[k][m[k]]), TRUE);
	filling = FALSE;
	g_autofree char *run = sys_path("/run/g4linux/power");
	gtk_widget_set_visible(service_note, !g_file_test(run, G_FILE_TEST_EXISTS));
}

static void on_set(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	if (!ok && error)
		message("Energy Saver's setting couldn't be changed.", error);
	fill_modes();
}

static void on_mode(GtkToggleButton *b, gpointer data)
{
	if (filling || !gtk_toggle_button_get_active(b))
		return;
	int k = GPOINTER_TO_INT(data) / 3, i = GPOINTER_TO_INT(data) % 3;
	const char *argv[] = {"/usr/bin/g4-power", "--set", k ? "battery" : "adapter", modes[i], NULL};
	run_privileged(argv, NULL, on_set, NULL);
}

/* "Power source: Battery, 84%" */
static gboolean fill_status(gpointer u)
{
	(void)u;
	double pc = -1;
	gboolean charging = FALSE, ac = TRUE;
	g_autofree char *dir = sys_path("/sys/class/power_supply");
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));) {
		g_autofree char *base = g_build_filename(dir, n, NULL), *type_f = g_build_filename(base, "type", NULL), *type = NULL;
		if (!g_file_get_contents(type_f, &type, NULL, NULL))
			continue;
		if (g_str_has_prefix(type, "Mains")) {
			g_autofree char *on_f = g_build_filename(base, "online", NULL), *on = NULL;
			if (g_file_get_contents(on_f, &on, NULL, NULL))
				ac = on[0] == '1';
		} else if (g_str_has_prefix(type, "Battery") && pc < 0) {
			g_autofree char *cf = g_build_filename(base, "capacity", NULL), *c = NULL;
			g_autofree char *nf = g_build_filename(base, "energy_now", NULL), *ff = g_build_filename(base, "energy_full", NULL);
			g_autofree char *now = NULL, *full = NULL, *sf = g_build_filename(base, "status", NULL), *st = NULL;
			if (g_file_get_contents(nf, &now, NULL, NULL) && g_file_get_contents(ff, &full, NULL, NULL) && atof(full) > 0)
				pc = CLAMP(100 * atof(now) / atof(full), 0, 100);
			else if (g_file_get_contents(cf, &c, NULL, NULL))
				pc = atof(c);
			charging = g_file_get_contents(sf, &st, NULL, NULL) && g_str_has_prefix(st, "Charging");
		}
	}
	g_autofree char *s = pc < 0 ? g_strdup("Power source: Power Adapter")
			     : g_strdup_printf("Power source: %s. Battery %.0f%%%s", ac ? "Power Adapter" : "Battery", pc,
					       charging ? ", charging" : ac && pc > 98 ? ", charged" : "");
	gtk_label_set_text(GTK_LABEL(status), s);
	return G_SOURCE_CONTINUE;
}

/* ---- The display ---- */

static void show_sleep_value(int i)
{
	int m = sleeps[i];
	g_autofree char *s = m ? say_duration(m * 60) : g_strdup("Never");
	gtk_label_set_text(GTK_LABEL(sleep_value), s);
}

static void on_sleep(GtkRange *r, gpointer u)
{
	(void)u;
	int i = CLAMP((int)gtk_range_get_value(r), 0, (int)G_N_ELEMENTS(sleeps) - 1);
	show_sleep_value(i);
	if (filling)
		return;
	g_autoptr(KvFile) kv = lock_file();
	kv_set_int(kv, "display-sleep", sleeps[i]);
	kv_save(kv);
}

void energy_shown(void)
{
	fill_modes();
	fill_status(NULL);
	if (!status_timer)
		status_timer = g_timeout_add_seconds(10, fill_status, NULL);
	g_autoptr(KvFile) kv = lock_file();
	int s = lock_seconds(kv, "display-sleep", 60, 600);
	int best = G_N_ELEMENTS(sleeps) - 1;
	for (int i = 0; s > 0 && i < (int)G_N_ELEMENTS(sleeps) - 1; i++)
		if (abs(sleeps[i] * 60 - s) < abs(sleeps[best] * 60 - s) || !sleeps[best])
			best = i;
	filling = TRUE;
	gtk_range_set_value(GTK_RANGE(sleep_scale), best);
	show_sleep_value(best);
	g_autofree char *mf = config_path("menubar");
	g_autoptr(KvFile) mb = kv_load(mf, NULL);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(battery_switch), kv_get_bool(mb, "battery", TRUE));
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(percent_switch), kv_get_bool(mb, "battery-percentage", FALSE));
	gtk_widget_set_sensitive(percent_switch, kv_get_bool(mb, "battery", TRUE));
	filling = FALSE;
	password_combo_fill(pass_combo);
}

/* ---- The battery in the menu bar ---- */

static void on_menubar(GObject *o, GParamSpec *ps, gpointer key)
{
	(void)ps;
	if (filling)
		return;
	g_autofree char *f = config_path("menubar");
	g_autoptr(KvFile) kv = kv_load(f, "# The menu bar's items, from System Settings.\n");
	kv_set_bool(kv, key, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(o)));
	kv_save(kv);
	shell_open("menubar");
	gtk_widget_set_sensitive(percent_switch, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(battery_switch)));
}

void energy_hidden(void)
{
	if (status_timer)
		g_source_remove(status_timer);
	status_timer = 0;
}

GtkWidget *energy_build(void)
{
	GtkWidget *page = page_new();
	status = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(status), 0);
	gtk_widget_set_margin_top(status, 12);
	gtk_box_pack_start(GTK_BOX(page), status, FALSE, FALSE, 0);
	for (int k = 0; k < 2; k++) {
		GtkWidget *g = group_new(page, k ? "On Battery" : "On Power Adapter");
		for (int i = 0; i < 3; i++) {
			GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
			radios[k][i] = i ? gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(radios[k][0]), mode_names[i])
					 : gtk_radio_button_new_with_label(NULL, mode_names[i]);
			gtk_box_pack_start(GTK_BOX(box), radios[k][i], FALSE, FALSE, 0);
			GtkWidget *n = note_new(mode_says[i]);
			gtk_widget_set_margin_start(n, 24);
			gtk_box_pack_start(GTK_BOX(box), n, FALSE, FALSE, 0);
			g_signal_connect(radios[k][i], "toggled", G_CALLBACK(on_mode), GINT_TO_POINTER(k * 3 + i));
			group_add(g, box);
		}
	}
	service_note = row_note(page, "Energy Saver's service (g4-power) isn't running: these apply once it starts.");
	gtk_widget_set_no_show_all(service_note, TRUE);

	GtkWidget *g = group_new(page, "Display");
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	GtkWidget *sl = slider_new(0, G_N_ELEMENTS(sleeps) - 1, 1, "1 min", "Never", &sleep_scale);
	for (guint i = 0; i < G_N_ELEMENTS(sleeps); i++)
		gtk_scale_add_mark(GTK_SCALE(sleep_scale), i, GTK_POS_BOTTOM, NULL);
	sleep_value = gtk_label_new("");
	gtk_widget_set_size_request(sleep_value, 80, -1);
	gtk_label_set_xalign(GTK_LABEL(sleep_value), 1);
	gtk_box_pack_start(GTK_BOX(row), sl, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(row), sleep_value, FALSE, FALSE, 0);
	group_row(g, "Turn the display off after", row);
	g_signal_connect(sleep_scale, "value-changed", G_CALLBACK(on_sleep), NULL);
	pass_combo = password_combo_new();
	group_row(g, "Require the password", pass_combo);
	row_note(page, "The display dims 15 seconds before it turns off; any key or the trackpad wakes it. "
		       "The password is asked for after the display turns off or the screen saver starts.");

	g = group_new(page, "Menu Bar");
	battery_switch = switch_new(TRUE, G_CALLBACK(on_menubar), "battery");
	group_row(g, "Show battery status in the menu bar", battery_switch);
	percent_switch = switch_new(FALSE, G_CALLBACK(on_menubar), "battery-percentage");
	group_row(g, "Show the percentage", percent_switch);
	energy_shown();
	return page;
}
