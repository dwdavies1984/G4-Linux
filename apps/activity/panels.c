/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The panel under the table, one for each view, as the Mac has it: a white box with
 * numbers either side of a graph of the last few minutes. Only the panel on show is
 * filled in and redrawn. */
#include "activity.h"

#include <math.h>
#include <string.h>

#define VALUES 8

typedef struct {
	GtkWidget *box, *graph;
	GtkWidget *keys[VALUES], *vals[VALUES], *rows[VALUES];
	GtkWidget *graph2, *graph2_box, *divider2;   /* the CPU view's second graph: AltiVec */
} Panel;

#define ALTIVEC_ROW 3           /* the CPU view's "AltiVec:" line */
#define GRAPH_ALTIVEC 100       /* (draw_graph's DATA for the AltiVec graph) */

static Panel P[N_TABS];
static GtkWidget *holder;                /* the panels, one shown at a time */
static int shown = -1;

/* ---- Building ---- */

static GtkWidget *column(void)
{
	GtkWidget *c = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	act_add_class(c, "col");
	gtk_widget_set_size_request(c, 218, -1);
	return c;
}

/* A "Key: value" line, with a rule under it unless it is the last. */
static void stat_row(Panel *p, int i, GtkWidget *col, const char *key, const char *cls, gboolean last)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	act_add_class(row, "row");
	if (last)
		act_add_class(row, "last");
	p->keys[i] = gtk_label_new(key);
	gtk_label_set_xalign(GTK_LABEL(p->keys[i]), 0);
	gtk_label_set_ellipsize(GTK_LABEL(p->keys[i]), PANGO_ELLIPSIZE_END);
	p->vals[i] = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(p->vals[i]), 1);
	if (cls)
		act_add_class(p->vals[i], cls);
	gtk_box_pack_start(GTK_BOX(row), p->keys[i], TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(row), p->vals[i], FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), row, FALSE, FALSE, 0);
	p->rows[i] = row;
}

static gboolean draw_graph(GtkWidget *w, cairo_t *cr, gpointer data);

static GtkWidget *graph_box(const char *title, int width, GtkWidget **area, int which)
{
	GtkWidget *g = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	act_add_class(g, "graph-box");
	gtk_widget_set_size_request(g, width, -1);
	GtkWidget *t = gtk_label_new(title);
	act_add_class(t, "graph-title");
	gtk_box_pack_start(GTK_BOX(g), t, FALSE, FALSE, 0);
	*area = gtk_drawing_area_new();
	gtk_widget_set_size_request(*area, -1, 58);
	g_signal_connect(*area, "draw", G_CALLBACK(draw_graph), GINT_TO_POINTER(which));
	gtk_box_pack_start(GTK_BOX(g), *area, TRUE, TRUE, 0);
	return g;
}

static GtkWidget *divider(void)
{
	GtkWidget *d = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	act_add_class(d, "divider");
	return d;
}

/* KEYS: the left column's, then NULL, then the right's. */
static void panel(int tab, const char *title, const char *const *keys, const char *const *classes)
{
	Panel *p = &P[tab];
	p->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	act_add_class(p->box, "panel");
	gtk_widget_set_halign(p->box, GTK_ALIGN_CENTER);
	GtkWidget *left = column(), *right = column();
	int i = 0, n_left = 0, n_right = 0;
	while (keys[n_left])
		n_left++;
	while (keys[n_left + 1 + n_right])
		n_right++;
	for (int k = 0; k < n_left; k++, i++)
		stat_row(p, i, left, keys[k], classes ? classes[k] : NULL, k == n_left - 1);
	for (int k = 0; k < n_right; k++, i++)
		stat_row(p, i, right, keys[n_left + 1 + k], NULL, k == n_right - 1);

	/* The CPU view: its load, and beside it AltiVec's share of it (both narrower then). */
	GtkWidget *g = graph_box(title, 196, &p->graph, tab);

	gtk_box_pack_start(GTK_BOX(p->box), left, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->box), divider(), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->box), g, FALSE, FALSE, 0);
	if (tab == TAB_CPU) {
		p->divider2 = divider();
		p->graph2_box = graph_box("ALTIVEC", 168, &p->graph2, GRAPH_ALTIVEC);
		gtk_box_pack_start(GTK_BOX(p->box), p->divider2, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(p->box), p->graph2_box, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(p->box), divider(), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->box), right, FALSE, FALSE, 0);
	gtk_widget_show_all(p->box);
	if (tab == TAB_CPU) {           /* (until its helper answers) */
		gtk_widget_hide(p->divider2);
		gtk_widget_hide(p->graph2_box);
		gtk_widget_hide(p->rows[ALTIVEC_ROW]);
		act_add_class(p->rows[ALTIVEC_ROW - 1], "last");
	}
	gtk_widget_set_no_show_all(p->box, TRUE);
	gtk_box_pack_start(GTK_BOX(holder), p->box, TRUE, FALSE, 0);
}

GtkWidget *panels_new(void)
{
	GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	act_add_class(bottom, "under-table");
	/* (Not a GtkStack: its own window left a band unpainted above it.) */
	holder = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(bottom), holder, FALSE, FALSE, 0);

	static const char *cpu[] = {"System:", "User:", "Idle:", "AltiVec:", NULL, "Threads:", "Processes:", "Load Average:", NULL};
	static const char *cpu_cls[] = {"red", "blue", NULL, "green"};
	panel(TAB_CPU, "CPU LOAD", cpu, cpu_cls);
	static const char *mem[] = {"Physical Memory:", "Memory Used:", "Cached Files:", "Swap Used:", NULL,
				    "App Memory:", "Kernel Memory:", "Compressed:", "Pressure:", NULL};
	panel(TAB_MEMORY, "MEMORY PRESSURE", mem, NULL);
	static const char *energy[] = {"Energy Saver:", "Processor:", "Graphics Core:", "Graphics Memory:", NULL,
				       "Remaining Charge:", "Time Remaining:", "Power Source:", "Power Drawn:", NULL};
	panel(TAB_ENERGY, "ENERGY IMPACT", energy, NULL);
	static const char *disk[] = {"Reads in:", "Writes out:", "Reads in/sec:", "Writes out/sec:", NULL,
				     "Data read:", "Data written:", "Data read/sec:", "Data written/sec:", NULL};
	static const char *disk_cls[] = {"blue", "red", NULL, NULL};
	panel(TAB_DISK, "DATA READ AND WRITTEN", disk, disk_cls);
	/* The right column: each network interface (up to four), in and out. */
	static const char *net[] = {"Packets in:", "Packets out:", "Data received:", "Data sent:", NULL,
				    "", "", "", "", NULL};
	static const char *net_cls[] = {"blue", "red", NULL, NULL};
	panel(TAB_NETWORK, "DATA RECEIVED AND SENT", net, net_cls);
	return bottom;
}

/* ---- Filling in ---- */

static void set(Panel *p, int i, const char *fmt, ...) G_GNUC_PRINTF(3, 4);
static void set(Panel *p, int i, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	g_autofree char *s = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	if (strcmp(gtk_label_get_text(GTK_LABEL(p->vals[i])), s))
		gtk_label_set_text(GTK_LABEL(p->vals[i]), s);
}

static void set_bytes(Panel *p, int i, double b, const char *suffix)
{
	g_autofree char *s = format_bytes(b);
	set(p, i, "%s%s", s, suffix);
}

/* A rate, short enough for a line beside an interface's name: "196 KB/s". */
static char *format_rate(double b)
{
	if (b < 1024)
		return g_strdup_printf("%.0f B/s", b);
	if (b < 1024 * 1024)
		return g_strdup_printf("%.0f KB/s", b / 1024);
	return g_strdup_printf("%.1f MB/s", b / (1024 * 1024));
}

/* 1234567 as "1,234,567". */
static char *grouped(guint64 n)
{
	g_autofree char *s = g_strdup_printf("%" G_GUINT64_FORMAT, n);
	GString *o = g_string_new("");
	size_t len = strlen(s);
	for (size_t i = 0; i < len; i++) {
		if (i && (len - i) % 3 == 0)
			g_string_append_c(o, ',');
		g_string_append_c(o, s[i]);
	}
	return g_string_free(o, FALSE);
}

static void set_count(Panel *p, int i, guint64 n)
{
	g_autofree char *s = grouped(n);
	set(p, i, "%s", s);
}

static const char *energy_saver_name(const char *mode)
{
	if (!strcmp(mode, "highest"))
		return "Highest";
	if (!strcmp(mode, "automatic"))
		return "Automatic";
	if (!strcmp(mode, "reduced"))
		return "Reduced";
	return mode;
}

/* AltiVec's line and graph: shown once its helper has answered, with how much of the
 * processor's work was AltiVec, and (in the tooltip) how much of its instructions. */
static void altivec_shown(Panel *p)
{
	gboolean on = sys.have_altivec, none = !on && sys.altivec_why[0];
	if (gtk_widget_get_visible(p->graph2_box) != (on || none)) {
		gtk_widget_set_size_request(gtk_widget_get_parent(p->graph), on || none ? 168 : 196, -1);
		gtk_widget_set_visible(p->divider2, on || none);
		gtk_widget_set_visible(p->graph2_box, on || none);
		gtk_widget_set_visible(p->rows[ALTIVEC_ROW], on || none);
		GtkStyleContext *idle = gtk_widget_get_style_context(p->rows[ALTIVEC_ROW - 1]);
		if (on || none)
			gtk_style_context_remove_class(idle, "last");
		else
			gtk_style_context_add_class(idle, "last");
	}
	GtkStyleContext *val = gtk_widget_get_style_context(p->vals[ALTIVEC_ROW]);
	g_autofree char *tip = NULL;
	if (none) {
		/* A G4 whose counters can't be read (a 7400 or 7410, for one): said, not hidden. */
		set(p, ALTIVEC_ROW, "%s", "Not available");
		gtk_style_context_remove_class(val, "green");
		gtk_style_context_add_class(val, "dim");
		tip = g_strdup_printf("Not available on this G4: %c%s.", g_ascii_toupper(sys.altivec_why[0]), sys.altivec_why + 1);
	} else if (on) {
		set(p, ALTIVEC_ROW, "%.2f%%", sys.altivec);
		gtk_style_context_remove_class(val, "dim");
		gtk_style_context_add_class(val, "green");
		tip = g_strdup_printf("The share of the processor's work that was AltiVec: %.1f%% of its "
				      "instructions, %.1f million a second.%s", sys.altivec_share,
				      sys.altivec_rate / 1e6, sys.altivec_own ? " Your own processes only: "
				      "Activity Monitor's AltiVec helper hasn't its permission to count every process." : "");
	} else {
		return;
	}
	gtk_widget_set_tooltip_text(p->rows[ALTIVEC_ROW], tip);
	gtk_widget_set_tooltip_text(p->graph2_box, tip);
}

static void fill(int tab)
{
	Panel *p = &P[tab];
	switch (tab) {
	case TAB_CPU:
		set(p, 0, "%.2f%%", sys.system);
		set(p, 1, "%.2f%%", sys.user);
		set(p, 2, "%.2f%%", sys.idle);
		altivec_shown(p);
		set_count(p, 4, sys.all_threads ? (guint64)sys.all_threads : (guint64)proc_totals.threads);
		set_count(p, 5, (guint64)proc_totals.processes);
		set(p, 6, "%.2f, %.2f, %.2f", sys.load[0], sys.load[1], sys.load[2]);
		break;
	case TAB_MEMORY:
		set_bytes(p, 0, sys.mem_total, "");
		set_bytes(p, 1, sys.mem_used, "");
		set_bytes(p, 2, sys.cached, "");
		if (sys.swap_total)
			set_bytes(p, 3, sys.swap_used, "");
		else
			set(p, 3, "None");
		set_bytes(p, 4, sys.app, "");
		set_bytes(p, 5, sys.kernel, "");
		if (sys.have_zram) {
			g_autofree char *used = format_bytes(sys.zram_used), *stored = format_bytes(sys.zram_stored);
			set(p, 6, "%s", sys.zram_stored ? used : "Nothing");
			gtk_widget_set_tooltip_text(p->rows[6], sys.zram_stored ? NULL : "Compressed memory (zram) holds nothing yet");
			if (sys.zram_stored) {
				g_autofree char *tip = g_strdup_printf("%s of memory, compressed into %s", stored, used);
				gtk_widget_set_tooltip_text(p->rows[6], tip);
			}
		} else {
			set(p, 6, "None");
		}
		set(p, 7, "%s", sys.pressure < 30 ? "Normal" : sys.pressure < 60 ? "Warning" : "Critical");
		break;
	case TAB_ENERGY:
		if (sys.have_power) {
			set(p, 0, "%s", sys.mode[0] ? energy_saver_name(sys.mode) : "On");
		} else {
			set(p, 0, "Not running");
			gtk_widget_set_tooltip_text(p->rows[0], "Energy Saver isn't running (g4-power), so the graphics clocks aren't known");
		}
		if (sys.cpu_mhz > 0 && sys.cpu_max_mhz > 0 && fabs(sys.cpu_max_mhz - sys.cpu_mhz) > 1)
			set(p, 1, "%.0f of %.0f MHz", sys.cpu_mhz, sys.cpu_max_mhz);
		else if (sys.cpu_mhz > 0)
			set(p, 1, "%.0f MHz", sys.cpu_mhz);
		else
			set(p, 1, "—");
		if (sys.gpu_core > 0)
			set(p, 2, "%.0f MHz", sys.gpu_core);
		else
			set(p, 2, "—");
		if (sys.gpu_mem > 0)
			set(p, 3, "%.0f MHz", sys.gpu_mem);
		else
			set(p, 3, "—");
		if (sys.have_battery) {
			set(p, 4, "%.0f%%", sys.battery_pc);
			if (sys.minutes_left > 0)
				set(p, 5, "%ld:%02ld%s", sys.minutes_left / 60, sys.minutes_left % 60, sys.charging ? " until full" : "");
			else
				set(p, 5, "%s", sys.adapter && sys.battery_pc > 98 ? "Charged" : "Calculating…");
		} else {
			set(p, 4, "No battery");
			set(p, 5, "—");
		}
		set(p, 6, "%s", sys.adapter ? "Power Adapter" : "Battery");
		if (sys.watts > 0)
			set(p, 7, "%.1f W", sys.watts);
		else
			set(p, 7, "—");
		break;
	case TAB_DISK:
		set_count(p, 0, sys.rd_ops);
		set_count(p, 1, sys.wr_ops);
		set(p, 2, "%.0f", sys.rd_ops_s);
		set(p, 3, "%.0f", sys.wr_ops_s);
		set_bytes(p, 4, sys.rd_bytes, "");
		set_bytes(p, 5, sys.wr_bytes, "");
		set_bytes(p, 6, sys.rd_s, "");
		set_bytes(p, 7, sys.wr_s, "");
		break;
	case TAB_NETWORK:
		set_count(p, 0, sys.rx_pkts);
		set_count(p, 1, sys.tx_pkts);
		set_bytes(p, 2, sys.rx_bytes, "");
		set_bytes(p, 3, sys.tx_bytes, "");
		for (int i = 0; i < 4; i++) {
			GtkWidget *row = p->rows[4 + i];
			if (i >= sys.n_ifs) {
				gtk_widget_set_visible(row, i == 0);
				if (i == 0) {
					gtk_label_set_text(GTK_LABEL(p->keys[4]), "No network");
					set(p, 4, "%s", "");
				}
				continue;
			}
			NetIf *it = &sys.ifs[i];
			gtk_widget_set_visible(row, TRUE);
			if (strcmp(gtk_label_get_text(GTK_LABEL(p->keys[4 + i])), it->name))
				gtk_label_set_text(GTK_LABEL(p->keys[4 + i]), it->name);
			g_autofree char *in = format_rate(it->rx_s), *out = format_rate(it->tx_s);
			set(p, 4 + i, "↓ %s  ↑ %s", in, out);
		}
		break;
	}
}

void panels_show(int tab)
{
	shown = tab;
	for (int t = 0; t < N_TABS; t++)
		gtk_widget_set_visible(P[t].box, t == tab);
	fill(tab);
	gtk_widget_queue_draw(P[tab].graph);
	if (P[tab].graph2)
		gtk_widget_queue_draw(P[tab].graph2);
}

void panels_update(void)
{
	if (shown < 0 || !holder || !gtk_widget_get_mapped(holder))
		return;
	fill(shown);
	gtk_widget_queue_draw(P[shown].graph);
	if (P[shown].graph2 && gtk_widget_get_visible(P[shown].graph2_box))
		gtk_widget_queue_draw(P[shown].graph2);
}

/* ---- Graphs ---- */

static double x_of(int k, double W)
{
	return W - (hist_count - 1 - k) * (W / (HIST - 1));
}

/* An area from the bottom (or, MIRROR, up or down from the middle), VALUE(k) of MAX. */
static void area(cairo_t *cr, double W, double H, HistKind h, HistKind below, double max, int dir,
		 double r, double g, double b)
{
	if (hist_count < 2)
		return;
	double base = dir ? H / 2 : H, span = dir ? H / 2 - 1 : H - 1;
	for (int k = 0; k < hist_count; k++) {
		double under = below != N_H ? hist_at(below, k) : 0;
		double v = CLAMP((hist_at(h, k) + under) / max, 0, 1);
		double y = base - (dir >= 0 ? 1 : -1) * v * span;
		if (k == 0)
			cairo_move_to(cr, x_of(k, W), y);
		else
			cairo_line_to(cr, x_of(k, W), y);
	}
	cairo_path_t *top = cairo_copy_path(cr);
	for (int k = hist_count - 1; k >= 0; k--) {
		double under = below != N_H ? CLAMP(hist_at(below, k) / max, 0, 1) : 0;
		cairo_line_to(cr, x_of(k, W), base - (dir >= 0 ? 1 : -1) * under * span);
	}
	cairo_close_path(cr);
	cairo_set_source_rgba(cr, r, g, b, .3);
	cairo_fill(cr);
	cairo_append_path(cr, top);
	cairo_path_destroy(top);
	cairo_set_source_rgb(cr, r, g, b);
	cairo_set_line_width(cr, 1.2);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_stroke(cr);
}

static double peak(HistKind a, HistKind b, double floor)
{
	double m = floor;
	for (int k = 0; k < hist_count; k++)
		m = MAX(m, MAX(hist_at(a, k), hist_at(b, k)));
	return m * 1.1;
}

static gboolean draw_graph(GtkWidget *w, cairo_t *cr, gpointer data)
{
	int tab = GPOINTER_TO_INT(data);
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	switch (tab) {
	case GRAPH_ALTIVEC:
		if (!sys.have_altivec) {
			/* (no counters on this G4: said in the graph's place) */
			GdkRGBA c = {.5, .5, .53, 1};
			gtk_style_context_lookup_color(gtk_widget_get_style_context(w), "g4_text_secondary", &c);
			PangoLayout *l = pango_cairo_create_layout(cr);
			PangoFontDescription *f = pango_font_description_from_string("Inter 9.5");
			pango_layout_set_font_description(l, f);
			pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
			pango_layout_set_text(l, "Not available\non this G4", -1);
			int tw, th;
			pango_layout_get_pixel_size(l, &tw, &th);
			gdk_cairo_set_source_rgba(cr, &c);
			cairo_move_to(cr, (W - tw) / 2, (H - th) / 2);
			pango_cairo_show_layout(cr, l);
			pango_font_description_free(f);
			g_object_unref(l);
			break;
		}
		/* Of the whole processor, as the CPU load beside it: the part of it that was AltiVec. */
		area(cr, W, H, H_ALTIVEC, N_H, 100, 0, .30, .76, .33);
		break;
	case TAB_CPU:
		/* System (red) at the bottom, the user's (blue) on top of it, as on the Mac. */
		area(cr, W, H, H_SYSTEM, N_H, 100, 0, .878, .267, .227);
		area(cr, W, H, H_USER, H_SYSTEM, 100, 0, .231, .616, .91);
		break;
	case TAB_MEMORY:
		/* Pressure as bars: green when there's memory to spare, yellow, then red. */
		for (int k = 0; k < hist_count; k++) {
			double v = hist_at(H_PRESSURE, k), h = MAX(2, (H - 1) * MAX(v, 8) / 100);
			if (v < 30)
				cairo_set_source_rgb(cr, .30, .76, .33);
			else if (v < 60)
				cairo_set_source_rgb(cr, .95, .74, .16);
			else
				cairo_set_source_rgb(cr, .88, .27, .23);
			double x = x_of(k, W), step = W / (HIST - 1);
			cairo_rectangle(cr, x - step, H - h, step + .6, h);
			cairo_fill(cr);
		}
		break;
	case TAB_ENERGY:
		area(cr, W, H, H_ENERGY, N_H, peak(H_ENERGY, H_ENERGY, 100), 0, .231, .616, .91);
		break;
	case TAB_DISK:
	case TAB_NETWORK: {
		/* In (or read) upwards in blue, out (or written) downwards in red. */
		HistKind in = tab == TAB_DISK ? H_RD : H_RX, out = tab == TAB_DISK ? H_WR : H_TX;
		double max = peak(in, out, tab == TAB_DISK ? 65536 : 4096);
		cairo_set_source_rgba(cr, .5, .5, .53, .35);   /* (the middle line: grey enough for Light and Dark) */
		cairo_rectangle(cr, 0, floor(H / 2), W, 1);
		cairo_fill(cr);
		area(cr, W, H, in, N_H, max, 1, .231, .616, .91);
		area(cr, W, H, out, N_H, max, -1, .878, .267, .227);
		break;
	}
	}
	return TRUE;
}
