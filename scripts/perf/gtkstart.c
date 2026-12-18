/* SPDX-License-Identifier: GPL-2.0-or-later */
/* gtkstart: where a small GTK app's start-up goes, on a G4 (the performance pass,
 * scripts/perf). It times, from the moment it was started:
 *   main        reaching main(): the kernel's exec and the dynamic linker loading and
 *               relocating GTK's libraries (see also LD_DEBUG=statistics)
 *   gtk_init    GDK opening the display (and GLX, unless GDK_GL=disable), GTK's
 *               settings and theme (its CSS parsed)
 *   fontconfig  fontconfig starting: its configuration read, its caches loaded
 *   fonts       the first text laid out (Pango's font map, the font file opened and
 *               its tables read, shaping): the font used is named
 *   icon        the first icon from the icon theme (its caches, an SVG drawn)
 *   window      a window like a small app's, mapped and first drawn
 *
 *   gtkstart [--split]   (--split: the first text a step at a time; and with
 *                        GDK_GL=disable, GTK_THEME=Adwaita... to compare)
 *
 * It needs no help: it prints the times and quits after its first frame. */
#include <fontconfig/fontconfig.h>
#include <gtk/gtk.h>
#include <pango/pangofc-font.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double t_start, t_mapped;

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_BOOTTIME, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* When this process was started: /proc/self/stat's start time (clock ticks after boot). */
static double started(void)
{
	char buf[1024];
	FILE *f = fopen("/proc/self/stat", "r");
	if (!f || !fgets(buf, sizeof buf, f))
		return now();
	fclose(f);
	char *p = strrchr(buf, ')') + 2;
	unsigned long long st = 0;
	for (int field = 3; field <= 22; field++) {
		if (field == 22)
			st = strtoull(p, NULL, 10);
		p = strchr(p, ' ') + 1;
	}
	return (double)st / sysconf(_SC_CLK_TCK);
}

static gboolean on_map(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w;
	(void)e;
	(void)u;
	t_mapped = now();
	return FALSE;
}

static gboolean on_drawn(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w;
	(void)cr;
	(void)u;
	double t = now();
	printf("window      %6.0f ms  (mapped at %.0f ms, first drawn at %.0f ms)\n", (t - t_start) * 1e3, (t_mapped - t_start) * 1e3,
	       (t - t_start) * 1e3);
	fflush(stdout);
	gtk_main_quit();
	return FALSE;
}

int main(int argc, char **argv)
{
	double t_main = now();
	t_start = started();
	printf("main        %6.0f ms  (exec and dynamic linking; to 10 ms)\n", (t_main - t_start) * 1e3);
	double t = now();
	gtk_init(&argc, &argv);
	printf("gtk_init    %6.0f ms  (+%.0f)\n", (now() - t_start) * 1e3, (now() - t) * 1e3);

	t = now();
	FcInit();
	printf("fontconfig  %6.0f ms  (+%.0f)\n", (now() - t_start) * 1e3, (now() - t) * 1e3);

	/* The first text, a step at a time (with --split): what GTK does inside its first
	 * widget's layout, done here by hand so each part can be timed. */
	if (argc > 1 && !strcmp(argv[1], "--split")) {
		GtkSettings *gs = gtk_settings_get_default();
		g_autofree char *theme = NULL, *fontname = NULL;
		g_object_get(gs, "gtk-theme-name", &theme, "gtk-font-name", &fontname, NULL);
		double s0 = now();
		GtkCssProvider *p = gtk_css_provider_new();
		g_autofree char *css = g_strdup_printf("/usr/share/themes/%s/gtk-3.0/gtk.css", theme);
		gtk_css_provider_load_from_path(p, css, NULL);
		double s1 = now();
		/* Of which Adwaita's, which G4 Linux's theme imports whole. */
		GtkCssProvider *pa = gtk_css_provider_new();
		gtk_css_provider_load_from_resource(pa, "/org/gtk/libgtk/theme/Adwaita/gtk-contained.css");
		printf("  split: of which Adwaita's gtk-contained.css alone %.0f ms\n", (now() - s1) * 1e3);
		s1 = now();
		PangoFontMap *fm = pango_cairo_font_map_get_default();
		double s2 = now();
		PangoContext *pc = pango_font_map_create_context(fm);
		double s3 = now();
		PangoFontDescription *fd = pango_font_description_from_string(fontname ? fontname : "Sans 10");
		PangoFontset *fs = pango_context_load_fontset(pc, fd, pango_language_get_default());
		double s4 = now();
		PangoLayout *pl = pango_layout_new(pc);
		pango_layout_set_font_description(pl, fd);
		pango_layout_set_text(pl, "Calculator 0123456789", -1);
		int w0, h0;
		pango_layout_get_pixel_size(pl, &w0, &h0);
		double s5 = now();
		GtkWidget *lab = gtk_label_new("Calculator");
		GtkStyleContext *sc = gtk_widget_get_style_context(lab);
		GdkRGBA col;
		gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &col);
		double s6 = now();
		printf("  split: theme CSS parsed again %.0f ms (%s); font map %.0f; context %.0f; default font loaded (fontconfig match) %.0f (%s);"
		       " first shaping %.0f; first GTK style (CSS cascade) %.0f\n",
		       (s1 - s0) * 1e3, theme, (s2 - s1) * 1e3, (s3 - s2) * 1e3, (s4 - s3) * 1e3, fontname, (s5 - s4) * 1e3,
		       (s6 - s5) * 1e3);
		(void)fs;
	}
	t = now();
	GtkWidget *probe = gtk_label_new("x");
	PangoLayout *l = gtk_widget_create_pango_layout(probe, "Calculator 0123456789");
	double t_ctx = now();
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	/* Which font file it took. */
	const char *file = "?";
	PangoLayoutLine *line = pango_layout_get_line_readonly(l, 0);
	if (line && line->runs) {
		PangoGlyphItem *run = line->runs->data;
		if (PANGO_IS_FC_FONT(run->item->analysis.font)) {
			FcPattern *pat = pango_fc_font_get_pattern(PANGO_FC_FONT(run->item->analysis.font));
			FcChar8 *f;
			if (FcPatternGetString(pat, FC_FILE, 0, &f) == FcResultMatch)
				file = (const char *)f;
		}
	}
	printf("fonts       %6.0f ms  (+%.0f: context %.0f, laid out %.0f; %s)\n", (now() - t_start) * 1e3, (now() - t) * 1e3,
	       (t_ctx - t) * 1e3, (now() - t_ctx) * 1e3, file);
	g_object_unref(l);

	t = now();
	GdkPixbuf *pb = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), "edit-copy-symbolic", 16, 0, NULL);
	if (pb)
		g_object_unref(pb);
	printf("icon        %6.0f ms  (+%.0f)\n", (now() - t_start) * 1e3, (now() - t) * 1e3);

	/* A window like a small app's: a grid of buttons, a label, an entry. */
	GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(win), "gtkstart");
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_container_add(GTK_CONTAINER(win), box);
	gtk_box_pack_start(GTK_BOX(box), gtk_entry_new(), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), gtk_label_new("0"), FALSE, FALSE, 0);
	GtkWidget *grid = gtk_grid_new();
	for (int i = 0; i < 20; i++) {
		char s[8];
		snprintf(s, sizeof s, "%d", i);
		gtk_grid_attach(GTK_GRID(grid), gtk_button_new_with_label(s), i % 4, i / 4, 1, 1);
	}
	gtk_box_pack_start(GTK_BOX(box), grid, TRUE, TRUE, 0);
	g_signal_connect(win, "map-event", G_CALLBACK(on_map), NULL);
	g_signal_connect_after(win, "draw", G_CALLBACK(on_drawn), NULL);
	gtk_widget_show_all(win);
	gtk_main();
	return 0;
}
