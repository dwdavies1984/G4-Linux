/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * stats.h: the menu bar's Activity, and Energy Saver (g4-shell).
 *
 * What the Mac is doing, looked at every 2 seconds: its temperatures and fan (the
 * PowerBook's ADT746x thermostat, or hwmon), the processor's speed and load, the
 * graphics core's clocks (from g4-power, which can read the GPU: /run/g4linux/power),
 * memory, and the battery's power (the PMU). In the menu bar, a little graph of the
 * processor's load and its temperature; a click opens the details, with live graphs
 * of the last four minutes.
 *
 * Energy Saver is in the battery's menu: Highest, Automatic or Reduced, for the power
 * adapter and for the battery, as Mac OS X had it (pkexec g4-power --set); then, as
 * Catalina's, Show Percentage and Open Energy Saver Preferences.
 *
 * The processor's item is in the menu bar only when it's asked for (System Settings >
 * Desktop & Dock: ~/.config/g4linux/menubar, processor=yes), and it's looked at every 2
 * seconds only then (g4-shell.c's load_menubar).
 */

#define HIST 120            /* samples kept: 4 minutes, one every 2 seconds */

typedef struct {
	double cpu_mhz, cpu_max_mhz, load;      /* load: 0-100 */
	double gpu_core, gpu_mem;               /* MHz; 0: not known */
	double cpu_temp, gpu_temp, fan_rpm;     /* -1: not known */
	double watts;                           /* through the battery; -1: not known */
	double battery_pc;                      /* -1: no battery */
	double mem_used, mem_total, swap_used;  /* MB */
	int adapter, have_power;                /* on the power adapter; g4-power running */
	char mode[16], adapter_mode[16], battery_mode[16];
} Stats;

static Stats hist[HIST];
static int hist_head, hist_count;           /* the next to write; how many there are */

static Stats *stat_at(int k)                /* k = 0: the oldest kept */
{
	return &hist[(hist_head - hist_count + k + HIST) % HIST];
}
static Stats *stats_now(void) { return hist_count ? stat_at(hist_count - 1) : NULL; }

static const char *energy_modes[] = {"highest", "automatic", "reduced"};
static const char *energy_names[] = {"Highest", "Automatic", "Reduced"};

/* ---- Looking ---- */

static double file_number(const char *path)
{
	g_autofree char *s = NULL;
	return g_file_get_contents(path, &s, NULL, NULL) ? g_ascii_strtod(s, NULL) : -1;
}

/* "key=value" or "key : value", a line of text. */
static gboolean text_value(const char *text, const char *key, char *out, size_t n)
{
	size_t k = strlen(key);
	for (const char *l = text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
		if (strncmp(l, key, k)) continue;
		const char *v = l + k;
		while (*v == ' ' || *v == '\t') v++;
		if (*v != '=' && *v != ':') continue;
		v++;
		while (*v == ' ' || *v == '\t') v++;
		size_t len = strcspn(v, "\n");
		if (len >= n) len = n - 1;
		memcpy(out, v, len);
		out[len] = 0;
		return TRUE;
	}
	return FALSE;
}

static void look_temperatures(Stats *s)
{
	s->cpu_temp = s->gpu_temp = s->fan_rpm = -1;
	const char *d = "/sys/devices/platform/temperatures";      /* therm_adt746x */
	for (int i = 1; i <= 3; i++) {
		char p[160];
		g_autofree char *where = NULL, *fan = NULL;
		snprintf(p, sizeof p, "%s/sensor%d_location", d, i);
		if (!g_file_get_contents(p, &where, NULL, NULL)) continue;
		snprintf(p, sizeof p, "%s/sensor%d_temperature", d, i);
		double t = file_number(p);
		if (t > 0) {
			if (strstr(where, "GPU")) s->gpu_temp = t;
			else if (s->cpu_temp < 0) s->cpu_temp = t;
		}
		snprintf(p, sizeof p, "%s/sensor%d_fan_speed", d, i);     /* "64 (4778 rpm)" */
		if (g_file_get_contents(p, &fan, NULL, NULL)) {
			char *o = strchr(fan, '(');
			if (o && g_ascii_strtod(o + 1, NULL) > s->fan_rpm) s->fan_rpm = g_ascii_strtod(o + 1, NULL);
		}
	}
	if (s->cpu_temp < 0) {                                      /* other Macs: hwmon */
		g_autoptr(GDir) h = g_dir_open("/sys/class/hwmon", 0, NULL);
		for (const char *n; h && (n = g_dir_read_name(h));) {
			g_autofree char *t = g_strdup_printf("/sys/class/hwmon/%s/temp1_input", n);
			double v = file_number(t);
			if (v > 0) { s->cpu_temp = v / 1000; break; }
		}
	}
}

static void look_processor(Stats *s)
{
	s->cpu_mhz = file_number("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq") / 1000;
	s->cpu_max_mhz = file_number("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq") / 1000;
	if (s->cpu_mhz <= 0) {
		g_autofree char *c = NULL;
		char v[32];
		if (g_file_get_contents("/proc/cpuinfo", &c, NULL, NULL) && text_value(c, "clock", v, sizeof v))
			s->cpu_mhz = s->cpu_max_mhz = g_ascii_strtod(v, NULL);
	}
	static unsigned long long last_total, last_idle;
	unsigned long long v[8] = {0}, total = 0;
	FILE *f = fopen("/proc/stat", "r");
	s->load = 0;
	if (f && fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) >= 4) {
		for (int i = 0; i < 8; i++) total += v[i];
		unsigned long long idle = v[3] + v[4];
		if (last_total && total > last_total)
			s->load = 100.0 * ((total - last_total) - (idle - last_idle)) / (total - last_total);
		last_total = total; last_idle = idle;
	}
	if (f) fclose(f);
}

static void look_power(Stats *s)
{
	g_autofree char *p = NULL, *info = NULL, *bat = NULL;
	char v[32];
	s->have_power = g_file_get_contents("/run/g4linux/power", &p, NULL, NULL);
	s->adapter = TRUE;
	s->gpu_core = s->gpu_mem = 0;
	s->mode[0] = s->adapter_mode[0] = s->battery_mode[0] = 0;
	if (s->have_power) {
		if (text_value(p, "source", v, sizeof v)) s->adapter = !strcmp(v, "adapter");
		text_value(p, "mode", s->mode, sizeof s->mode);
		text_value(p, "adapter", s->adapter_mode, sizeof s->adapter_mode);
		text_value(p, "battery", s->battery_mode, sizeof s->battery_mode);
		if (text_value(p, "gpu_core_mhz", v, sizeof v)) s->gpu_core = g_ascii_strtod(v, NULL);
		if (text_value(p, "gpu_memory_mhz", v, sizeof v)) s->gpu_mem = g_ascii_strtod(v, NULL);
	} else if (g_file_get_contents("/proc/pmu/info", &info, NULL, NULL) && text_value(info, "AC Power", v, sizeof v)) {
		s->adapter = atoi(v) != 0;
	}
	/* The battery: the PMU's current (mA) and voltage (mV), its charge. */
	s->watts = -1; s->battery_pc = -1;
	if (g_file_get_contents("/proc/pmu/battery_0", &bat, NULL, NULL)) {
		char c[32], vo[32], ch[32], mx[32];
		if (text_value(bat, "current", c, sizeof c) && text_value(bat, "voltage", vo, sizeof vo))
			s->watts = fabs(g_ascii_strtod(c, NULL)) * g_ascii_strtod(vo, NULL) / 1e6;
		if (text_value(bat, "charge", ch, sizeof ch) && text_value(bat, "max_charge", mx, sizeof mx) && g_ascii_strtod(mx, NULL) > 0)
			s->battery_pc = CLAMP(100 * g_ascii_strtod(ch, NULL) / g_ascii_strtod(mx, NULL), 0, 100);
	} else if (battery >= 0) {
		s->battery_pc = battery;
	}
}

static void look_memory(Stats *s)
{
	g_autofree char *m = NULL;
	char v[32];
	double total = 0, avail = 0, swap_total = 0, swap_free = 0;
	if (g_file_get_contents("/proc/meminfo", &m, NULL, NULL)) {
		if (text_value(m, "MemTotal", v, sizeof v)) total = g_ascii_strtod(v, NULL);
		if (text_value(m, "MemAvailable", v, sizeof v)) avail = g_ascii_strtod(v, NULL);
		if (text_value(m, "SwapTotal", v, sizeof v)) swap_total = g_ascii_strtod(v, NULL);
		if (text_value(m, "SwapFree", v, sizeof v)) swap_free = g_ascii_strtod(v, NULL);
	}
	s->mem_total = total / 1024;
	s->mem_used = (total - avail) / 1024;
	s->swap_used = (swap_total - swap_free) / 1024;
}

static void take_sample(void)
{
	Stats s;
	memset(&s, 0, sizeof s);
	look_temperatures(&s);
	look_processor(&s);
	look_power(&s);
	look_memory(&s);
	hist[hist_head] = s;
	hist_head = (hist_head + 1) % HIST;
	if (hist_count < HIST) hist_count++;
}

/* ---- Graphs ---- */

enum { G_LOAD, G_TEMPS, G_POWER, G_MEMORY };

static void graph_series(cairo_t *cr, double W, double H, int which, double lo, double hi,
			 double r, double g, double b, gboolean fill)
{
	if (hist_count < 2) return;
	double step = W / (HIST - 1);
	int started = 0;
	double first_x = 0, last_x = 0;
	for (int k = 0; k < hist_count; k++) {
		Stats *s = stat_at(k);
		double v = which == 0 ? s->load : which == 1 ? s->cpu_temp : which == 2 ? s->gpu_temp
			 : which == 3 ? (s->watts < 0 ? 0 : s->watts) : s->mem_used;
		if (v < 0) continue;
		double x = W - (hist_count - 1 - k) * step;
		double y = H - 2 - (H - 4) * CLAMP((v - lo) / (hi - lo), 0, 1);
		if (!started) { cairo_move_to(cr, x, y); first_x = x; started = 1; }
		else cairo_line_to(cr, x, y);
		last_x = x;
	}
	if (!started) return;
	if (fill) {
		cairo_path_t *line = cairo_copy_path(cr);
		cairo_line_to(cr, last_x, H);
		cairo_line_to(cr, first_x, H);
		cairo_close_path(cr);
		cairo_set_source_rgba(cr, r, g, b, .22);
		cairo_fill(cr);
		cairo_append_path(cr, line);
		cairo_path_destroy(line);
	}
	cairo_set_source_rgb(cr, r, g, b);
	cairo_set_line_width(cr, 1.5);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_stroke(cr);
}

static gboolean draw_graph(GtkWidget *w, cairo_t *cr, gpointer data)
{
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	rounded(cr, .5, .5, W - 1, H - 1, 5);
	set_look(cr, 0xffffff, 0x1e1e1f, 1);
	cairo_fill_preserve(cr);
	set_look(cr, 0xd9d9de, 0x3d3d40, 1);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	cairo_save(cr);
	rounded(cr, 1, 1, W - 2, H - 2, 4.5);
	cairo_clip(cr);
	for (int i = 1; i < 4; i++) {                       /* quarter lines */
		cairo_move_to(cr, 0, round(H * i / 4) + .5);
		cairo_line_to(cr, W, round(H * i / 4) + .5);
	}
	set_look(cr, 0xf0f0f2, 0x2a2a2c, 1);
	cairo_stroke(cr);
	Stats *now = stats_now();
	switch (GPOINTER_TO_INT(data)) {
	case G_LOAD:
		graph_series(cr, W, H, 0, 0, 100, .04, .47, .94, TRUE);
		break;
	case G_TEMPS:
		graph_series(cr, W, H, 2, 30, 90, .96, .55, .1, FALSE);
		graph_series(cr, W, H, 1, 30, 90, .9, .2, .2, FALSE);
		break;
	case G_POWER:
		graph_series(cr, W, H, 3, 0, 30, .18, .72, .32, TRUE);
		break;
	case G_MEMORY:
		graph_series(cr, W, H, 4, 0, now && now->mem_total > 0 ? now->mem_total : 1024, .55, .35, .85, TRUE);
		break;
	}
	cairo_restore(cr);
	return TRUE;
}

/* ---- The menu bar item: the load, and the processor's temperature ---- */

static GtkWidget *stats_area, *stats_pop, *stats_labels[6], *stats_graphs[4];

static gboolean draw_stats(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double H = gtk_widget_get_allocated_height(w), y0 = (H - 12) / 2;
	/* The last 14 samples of the load, as bars (the first ones, before there are 14, as
	 * at rest: the item has its width from the start). */
	for (int k = 0; k < 14; k++) {
		int i = hist_count - 14 + k;
		double v = i < 0 ? 0 : CLAMP(stat_at(i)->load / 100, 0, 1), h = MAX(1, 12 * v);
		ink(w, cr, .35 + .65 * v);
		cairo_rectangle(cr, k * 1.5 + .5, y0 + 12 - h, 1, h);
		cairo_fill(cr);
	}
	Stats *s = stats_now();
	if (s && s->cpu_temp > 0) {
		/* At the right-hand end, its figures all as wide: it doesn't move. */
		g_autofree char *t = g_strdup_printf("%.0f°", s->cpu_temp);
		PangoLayout *l = gtk_widget_create_pango_layout(w, t);
		PangoAttrList *a = pango_attr_list_new();
		pango_attr_list_insert(a, pango_attr_font_features_new("tnum 1"));
		pango_layout_set_attributes(l, a);
		pango_attr_list_unref(a);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		ink(w, cr, 1);
		cairo_move_to(cr, gtk_widget_get_allocated_width(w) - lw, (H - lh) / 2);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	return TRUE;
}

static void stats_label(int i, const char *markup)
{
	if (stats_labels[i]) gtk_label_set_markup(GTK_LABEL(stats_labels[i]), markup);
}

static void stats_fill(void)
{
	Stats *s = stats_now();
	if (!s || !stats_pop) return;
	g_autofree char *a = g_strdup_printf("%.0f MHz of %.0f · <b>%.0f%%</b> busy", s->cpu_mhz, s->cpu_max_mhz > 0 ? s->cpu_max_mhz : s->cpu_mhz, s->load);
	stats_label(0, a);
	GString *t = g_string_new("");
	if (s->cpu_temp > 0) g_string_append_printf(t, "<span foreground='#e63333'>●</span> Processor <b>%.0f °C</b>", s->cpu_temp);
	if (s->gpu_temp > 0) g_string_append_printf(t, "%s<span foreground='#f58c1a'>●</span> Graphics <b>%.0f °C</b>", t->len ? "   " : "", s->gpu_temp);
	if (s->fan_rpm >= 0) g_string_append_printf(t, "\nFan %s", s->fan_rpm > 0 ? "" : "off");
	if (s->fan_rpm > 0) g_string_append_printf(t, "<b>%.0f rpm</b>", s->fan_rpm);
	stats_label(1, t->len ? t->str : "No temperature sensors found");
	g_string_free(t, TRUE);
	g_autofree char *g = s->gpu_core > 0 ? g_strdup_printf("Core <b>%.0f MHz</b> · memory <b>%.0f MHz</b>", s->gpu_core, s->gpu_mem)
					    : g_strdup("Its clocks are read by Energy Saver (g4-power)");
	stats_label(2, g);
	GString *p = g_string_new(s->adapter ? "Power adapter" : "Battery");
	if (s->battery_pc >= 0) g_string_append_printf(p, " · battery <b>%.0f%%</b>", s->battery_pc);
	if (s->watts > 0) g_string_append_printf(p, " · <b>%.1f W</b> %s", s->watts, s->adapter ? "charging" : "used");
	if (s->mode[0]) {
		int m = 0;
		while (m < 2 && strcmp(energy_modes[m], s->mode)) m++;
		g_string_append_printf(p, "\nEnergy Saver: <b>%s</b>", energy_names[m]);
	}
	stats_label(3, p->str);
	g_string_free(p, TRUE);
	g_autofree char *m = g_strdup_printf("<b>%.0f MB</b> of %.2f GB in use%s", s->mem_used, s->mem_total / 1024,
					     s->swap_used >= 1 ? "" : " · nothing compressed");
	if (s->swap_used >= 1) {
		g_autofree char *mm = g_strdup_printf("%s · %.0f MB compressed", m, s->swap_used);
		stats_label(4, mm);
	} else {
		stats_label(4, m);
	}
	for (int i = 0; i < 4; i++)
		if (stats_graphs[i]) gtk_widget_queue_draw(stats_graphs[i]);
}

static GtkWidget *stats_section(GtkWidget *box, const char *title, int label, int graph)
{
	GtkWidget *h = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(h), "g4-app");
	gtk_box_pack_start(GTK_BOX(box), h, FALSE, FALSE, 0);
	stats_labels[label] = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(stats_labels[label]), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(stats_labels[label]), "g4-stat");
	gtk_box_pack_start(GTK_BOX(box), stats_labels[label], FALSE, FALSE, 2);
	if (graph >= 0) {
		stats_graphs[graph] = gtk_drawing_area_new();
		gtk_widget_set_size_request(stats_graphs[graph], 280, 44);
		g_signal_connect(stats_graphs[graph], "draw", G_CALLBACK(draw_graph), GINT_TO_POINTER(graph));
		gtk_box_pack_start(GTK_BOX(box), stats_graphs[graph], FALSE, FALSE, 4);
	}
	return h;
}

static void on_stats_more(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	gtk_widget_hide(stats_pop);
	run("g4-sysinfo || g4-shell --about");
}

static void on_stats_open(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	gtk_widget_hide(stats_pop);
	run("g4-activity");
}

static gboolean on_stats(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)e; (void)u;
	if (!stats_pop) {
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		gtk_container_set_border_width(GTK_CONTAINER(box), 14);
		stats_section(box, "Processor", 0, G_LOAD);
		stats_section(box, "Temperature", 1, G_TEMPS);
		stats_section(box, "Graphics", 2, -1);
		stats_section(box, "Power", 3, G_POWER);
		stats_section(box, "Memory", 4, G_MEMORY);
		GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		GtkWidget *open = gtk_button_new_with_label("Open Activity Monitor");
		g_signal_connect(open, "clicked", G_CALLBACK(on_stats_open), NULL);
		GtkWidget *more = gtk_button_new_with_label("System Information…");
		g_signal_connect(more, "clicked", G_CALLBACK(on_stats_more), NULL);
		gtk_box_pack_end(GTK_BOX(buttons), more, FALSE, FALSE, 0);
		gtk_box_pack_end(GTK_BOX(buttons), open, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), buttons, FALSE, FALSE, 6);
		stats_pop = pop_new(box);
	}
	stats_fill();
	pop_show(stats_pop, middle_of(w));
	return TRUE;
}

/* The item as wide as what it shows: the bars, and the temperature where it's known
 * (its width for two figures, all figures as wide: it doesn't move). */
static void stats_size(void)
{
	Stats *s = stats_now();
	int want = 21;
	if (s && s->cpu_temp > 0) {
		PangoLayout *l = gtk_widget_create_pango_layout(stats_area, "00°");
		PangoAttrList *a = pango_attr_list_new();
		pango_attr_list_insert(a, pango_attr_font_features_new("tnum 1"));
		pango_layout_set_attributes(l, a);
		pango_attr_list_unref(a);
		int lw;
		pango_layout_get_pixel_size(l, &lw, NULL);
		g_object_unref(l);
		want = 21 + 5 + lw;
	}
	int w;
	gtk_widget_get_size_request(stats_area, &w, NULL);
	if (w != want)
		gtk_widget_set_size_request(stats_area, want, BAR);
}

static gboolean stats_tick(gpointer u)
{
	(void)u;
	take_sample();
	if (stats_area) stats_size();
	if (stats_area) gtk_widget_queue_draw(stats_area);
	if (stats_pop && gtk_widget_get_visible(stats_pop)) stats_fill();
	return G_SOURCE_CONTINUE;
}

/* ---- Energy Saver, in the battery's menu ---- */

static GtkWidget *energy_items[2][3], *energy_heads[2], *power_source_item, *battery_state_item, *percentage_item;
static gboolean energy_quiet;               /* setting the ticks from what's set: not a choice */

static void on_energy(GtkCheckMenuItem *m, gpointer data)
{
	if (energy_quiet || !gtk_check_menu_item_get_active(m)) return;
	int src = GPOINTER_TO_INT(data) / 3, mode = GPOINTER_TO_INT(data) % 3;
	energy_quiet = TRUE;
	for (int i = 0; i < 3; i++)
		if (i != mode) gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(energy_items[src][i]), FALSE);
	energy_quiet = FALSE;
	g_autofree char *cmd = g_strdup_printf("pkexec /usr/bin/g4-power --set %s %s", src ? "battery" : "adapter", energy_modes[mode]);
	run(cmd);
}

static void on_energy_menu(GtkWidget *menu, gpointer u)
{
	(void)menu; (void)u;
	take_sample();
	Stats *s = stats_now();
	g_autofree char *src = g_strdup_printf("Power Source: %s", s->adapter ? "Power Adapter" : "Battery");
	gtk_menu_item_set_label(GTK_MENU_ITEM(power_source_item), src);
	g_autofree char *bat = s->battery_pc >= 0
		? g_strdup_printf("Battery: %.0f%%%s", s->battery_pc, charging ? ", charging" : s->adapter && s->battery_pc > 98 ? ", charged" : "")
		: g_strdup("No battery");
	gtk_menu_item_set_label(GTK_MENU_ITEM(battery_state_item), bat);
	const char *set[2] = {s->adapter_mode, s->battery_mode};
	energy_quiet = TRUE;
	for (int k = 0; k < 2; k++) {
		int m = -1;
		for (int i = 0; i < 3; i++) {
			gboolean on = s->have_power && !strcmp(set[k], energy_modes[i]);
			if (on) m = i;
			gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(energy_items[k][i]), on);
		}
		g_autofree char *head = g_strdup_printf("%s: %s", k ? "On Battery" : "On Power Adapter",
							m >= 0 ? energy_names[m] : "not running");
		gtk_menu_item_set_label(GTK_MENU_ITEM(energy_heads[k]), head);
		gtk_widget_set_sensitive(energy_heads[k], s->have_power);
	}
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(percentage_item), bar_percentage);
	energy_quiet = FALSE;
}

/* Show Percentage: kept where System Settings keeps it, and shown at once. */
static void on_percentage(GtkCheckMenuItem *m, gpointer u)
{
	(void)u;
	if (energy_quiet)
		return;
	conf_set("menubar", "battery-percentage", gtk_check_menu_item_get_active(m) ? "yes" : "no");
	load_menubar();
}

static GtkWidget *energy_menu(void)
{
	GtkWidget *menu = gtk_menu_new();
	g_signal_connect(menu, "show", G_CALLBACK(on_energy_menu), NULL);
	power_source_item = menu_add(menu, "Power Source:", NULL, NULL);
	battery_state_item = menu_add(menu, "Battery:", NULL, NULL);
	gtk_widget_set_sensitive(power_source_item, FALSE);
	gtk_widget_set_sensitive(battery_state_item, FALSE);
	menu_line(menu);
	GtkWidget *title = menu_add(menu, "Energy Saver", NULL, NULL);
	gtk_widget_set_sensitive(title, FALSE);
	static const char *what[3] = {
		"Highest: full speed, always",
		"Automatic: fast when busy, cool when not",
		"Reduced: slowest and coolest",
	};
	for (int k = 0; k < 2; k++) {
		GtkWidget *sub = gtk_menu_new();
		for (int i = 0; i < 3; i++) {
			GtkWidget *it = gtk_check_menu_item_new_with_label(what[i]);
			gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(it), TRUE);
			g_signal_connect(it, "toggled", G_CALLBACK(on_energy), GINT_TO_POINTER(k * 3 + i));
			gtk_menu_shell_append(GTK_MENU_SHELL(sub), it);
			energy_items[k][i] = it;
		}
		style_menu(sub);
		energy_heads[k] = menu_add(menu, k ? "On Battery" : "On Power Adapter", NULL, NULL);
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(energy_heads[k]), sub);
	}
	menu_line(menu);
	percentage_item = gtk_check_menu_item_new_with_label("Show Percentage");
	g_signal_connect(percentage_item, "toggled", G_CALLBACK(on_percentage), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), percentage_item);
	menu_add(menu, "Open Energy Saver Preferences…", G_CALLBACK(on_run), "g4-settings energy");
	style_menu(menu);
	return menu;
}
