/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Markup's toolbar and shapes (see markup.h). The toolbar is the Mac's, left to right:
 * select, pen, highlighter, shapes (rectangle, oval, line, arrow), text, signature;
 * line width and colour; rotate, crop and size; then undo, Duplicate and Done. The
 * glyphs are drawn here, so they look the same in any icon theme. Signatures are drawn
 * once with the trackpad and kept in ~/.local/share/g4linux/signatures.ini. */
#include "markup.h"

#include <math.h>
#include <string.h>

static const double widths[4] = {1, 2.5, 5, 9};        /* on screen, in pixels */
static const char *const colour_names[8] = {"#000000", "#e03a3e", "#f5821f", "#fdb827", "#61bb46", "#009ddc", "#963d97", "#ffffff"};

struct Markup {
	GtkWindow *parent;
	MarkupHooks h;
	gpointer data;
	GtkWidget *bar, *tool[T_COUNT], *shapes_btn, *colour_btn, *width_btn, *undo_btn, *crop_btn, *size_btn;
	GtkWidget *swatch;
	MkTool tool_now, shape_tool;
	GdkRGBA colour;
	int width_i;
	GPtrArray *shapes;      /* MkShape*: those held (a picture's, until saved) */
	MkShape *cur, *sel;
	int page;
	double scale, ax, ay, mx, my;
	gboolean syncing, can_undo;
	/* The crop box being chosen. */
	gboolean have_crop;
	int crop_page;
	double c0x, c0y, c1x, c1y;
	/* Signatures: each a GArray of MkPt (strokes split by NAN), in a box 1 wide. */
	GPtrArray *sigs;
	int sig_chosen;
};

/* ---- Shapes ---- */

MkShape *mk_shape_new(MkTool kind, int page)
{
	MkShape *s = g_new0(MkShape, 1);
	s->kind = kind;
	s->page = page;
	s->pts = g_array_new(FALSE, FALSE, sizeof(MkPt));
	return s;
}

MkShape *mk_shape_copy(const MkShape *s)
{
	MkShape *c = g_new(MkShape, 1);
	*c = *s;
	c->pts = g_array_copy(s->pts);
	c->text = g_strdup(s->text);
	return c;
}

void mk_shape_free(MkShape *s)
{
	if (!s)
		return;
	g_array_free(s->pts, TRUE);
	g_free(s->text);
	g_free(s);
}

static PangoLayout *text_layout(cairo_t *cr, const MkShape *s)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *fd = pango_font_description_from_string("Sans");
	pango_font_description_set_absolute_size(fd, MAX(s->width, 1) * PANGO_SCALE);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_text(l, s->text ? s->text : "", -1);
	return l;
}

static void arrow_head(cairo_t *cr, double x0, double y0, double x1, double y1, double w)
{
	double a = atan2(y1 - y0, x1 - x0), len = MAX(w * 4, 9);
	cairo_move_to(cr, x1 - len * cos(a - .45), y1 - len * sin(a - .45));
	cairo_line_to(cr, x1, y1);
	cairo_line_to(cr, x1 - len * cos(a + .45), y1 - len * sin(a + .45));
}

void mk_shape_draw(cairo_t *cr, const MkShape *s)
{
	cairo_save(cr);
	cairo_new_path(cr);
	cairo_set_line_width(cr, s->width);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	gdk_cairo_set_source_rgba(cr, &s->colour);
	switch (s->kind) {
	case T_PEN: case T_SIGN: case T_HIGHLIGHT: {
		if (s->kind == T_HIGHLIGHT) {
			/* A highlighter tints what's under it, as ink would. */
			cairo_set_operator(cr, CAIRO_OPERATOR_MULTIPLY);
			cairo_set_source_rgba(cr, s->colour.red, s->colour.green, s->colour.blue, .55);
			cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE);
		}
		gboolean open = FALSE;
		for (guint i = 0; i < s->pts->len; i++) {
			MkPt p = g_array_index(s->pts, MkPt, i);
			if (isnan(p.x)) {
				open = FALSE;
				continue;
			}
			if (!open)
				cairo_move_to(cr, p.x, p.y);
			cairo_line_to(cr, p.x, p.y);
			open = TRUE;
		}
		cairo_stroke(cr);
		break;
	}
	case T_RECT:
		cairo_rectangle(cr, MIN(s->x0, s->x1), MIN(s->y0, s->y1), fabs(s->x1 - s->x0), fabs(s->y1 - s->y0));
		cairo_stroke(cr);
		break;
	case T_OVAL: {
		double w = fabs(s->x1 - s->x0) / 2, h = fabs(s->y1 - s->y0) / 2;
		if (w < .5 || h < .5)
			break;
		cairo_save(cr);
		cairo_translate(cr, (s->x0 + s->x1) / 2, (s->y0 + s->y1) / 2);
		cairo_scale(cr, w, h);
		cairo_arc(cr, 0, 0, 1, 0, 2 * G_PI);
		cairo_restore(cr);
		cairo_stroke(cr);
		break;
	}
	case T_LINE: case T_ARROW:
		cairo_move_to(cr, s->x0, s->y0);
		cairo_line_to(cr, s->x1, s->y1);
		if (s->kind == T_ARROW)
			arrow_head(cr, s->x0, s->y0, s->x1, s->y1, s->width);
		cairo_stroke(cr);
		break;
	case T_TEXT: {
		PangoLayout *l = text_layout(cr, s);
		cairo_move_to(cr, s->x0, s->y0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		break;
	}
	default:
		break;
	}
	cairo_restore(cr);
}

void mk_shape_bounds(const MkShape *s, double *x0, double *y0, double *x1, double *y1)
{
	double a = G_MAXDOUBLE, b = G_MAXDOUBLE, c = -G_MAXDOUBLE, d = -G_MAXDOUBLE;
	if (s->kind == T_PEN || s->kind == T_SIGN || s->kind == T_HIGHLIGHT) {
		for (guint i = 0; i < s->pts->len; i++) {
			MkPt p = g_array_index(s->pts, MkPt, i);
			if (isnan(p.x))
				continue;
			a = MIN(a, p.x); b = MIN(b, p.y); c = MAX(c, p.x); d = MAX(d, p.y);
		}
	} else if (s->kind == T_TEXT) {
		int lines = 1, longest = 0, cur = 0;
		for (const char *t = s->text; t && *t; t = g_utf8_next_char(t)) {
			if (*t == '\n') {
				lines++;
				cur = 0;
			} else if (++cur > longest) {
				longest = cur;
			}
		}
		a = s->x0; b = s->y0; c = s->x0 + s->width * .6 * MAX(longest, 1); d = s->y0 + s->width * 1.25 * lines;
	} else {
		a = MIN(s->x0, s->x1); b = MIN(s->y0, s->y1); c = MAX(s->x0, s->x1); d = MAX(s->y0, s->y1);
	}
	double m = s->kind == T_TEXT ? 0 : s->width / 2;
	*x0 = a - m; *y0 = b - m; *x1 = c + m; *y1 = d + m;
}

void mk_shape_move(MkShape *s, double dx, double dy)
{
	for (guint i = 0; i < s->pts->len; i++) {
		MkPt *p = &g_array_index(s->pts, MkPt, i);
		if (!isnan(p->x)) {
			p->x += dx;
			p->y += dy;
		}
	}
	s->x0 += dx; s->y0 += dy; s->x1 += dx; s->y1 += dy;
}

/* ---- Signatures ---- */

static char *sig_file(void)
{
	return g_build_filename(g_get_user_data_dir(), "g4linux", "signatures.ini", NULL);
}

static void sigs_load(Markup *m)
{
	m->sigs = g_ptr_array_new_with_free_func((GDestroyNotify)g_array_unref);
	g_autofree char *f = sig_file();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return;
	g_auto(GStrv) keys = g_key_file_get_keys(k, "Signatures", NULL, NULL);
	for (char **key = keys; key && *key; key++) {
		g_autofree char *v = g_key_file_get_string(k, "Signatures", *key, NULL);
		if (!v)
			continue;
		GArray *a = g_array_new(FALSE, FALSE, sizeof(MkPt));
		g_auto(GStrv) strokes = g_strsplit(v, "|", -1);
		for (char **st = strokes; *st; st++) {
			g_auto(GStrv) pts = g_strsplit(*st, ";", -1);
			for (char **p = pts; *p; p++) {
				MkPt pt;
				if (sscanf(*p, "%lf,%lf", &pt.x, &pt.y) == 2)
					g_array_append_val(a, pt);
			}
			MkPt gap = {NAN, NAN};
			g_array_append_val(a, gap);
		}
		g_ptr_array_add(m->sigs, a);
	}
}

static void sigs_save(Markup *m)
{
	g_autofree char *f = sig_file();
	g_autofree char *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) k = g_key_file_new();
	for (guint i = 0; i < m->sigs->len; i++) {
		GArray *a = m->sigs->pdata[i];
		GString *s = g_string_new("");
		for (guint j = 0; j < a->len; j++) {
			MkPt p = g_array_index(a, MkPt, j);
			if (isnan(p.x)) {
				if (s->len && s->str[s->len - 1] != '|')
					g_string_append_c(s, '|');
				continue;
			}
			char x[G_ASCII_DTOSTR_BUF_SIZE], y[G_ASCII_DTOSTR_BUF_SIZE];
			g_ascii_formatd(x, sizeof x, "%.4f", p.x);
			g_ascii_formatd(y, sizeof y, "%.4f", p.y);
			g_string_append_printf(s, "%s%s,%s", s->len && s->str[s->len - 1] != '|' ? ";" : "", x, y);
		}
		char key[16];
		g_snprintf(key, sizeof key, "signature%u", i + 1);
		g_key_file_set_string(k, "Signatures", key, s->str);
		g_string_free(s, TRUE);
	}
	g_key_file_save_to_file(k, f, NULL);
}

typedef struct {
	GArray *pts;
	gboolean down;
} SigPad;

static gboolean pad_draw(GtkWidget *w, cairo_t *cr, SigPad *p)
{
	int wd = gtk_widget_get_allocated_width(w), ht = gtk_widget_get_allocated_height(w);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_paint(cr);
	cairo_set_source_rgb(cr, .75, .75, .78);
	cairo_set_line_width(cr, 1);
	cairo_move_to(cr, 24, ht - 40.5);
	cairo_line_to(cr, wd - 24, ht - 40.5);
	cairo_stroke(cr);
	MkShape s = {T_SIGN, {0, 0, 0, 1}, 2.2, p->pts, 0, 0, 0, 0, NULL, 0};
	mk_shape_draw(cr, &s);
	return TRUE;
}

static gboolean pad_press(GtkWidget *w, GdkEventButton *e, SigPad *p)
{
	if (e->button != 1)
		return FALSE;
	p->down = TRUE;
	MkPt pt = {e->x, e->y};
	g_array_append_val(p->pts, pt);
	gtk_widget_queue_draw(w);
	return TRUE;
}

static gboolean pad_motion(GtkWidget *w, GdkEventMotion *e, SigPad *p)
{
	if (!p->down)
		return FALSE;
	MkPt pt = {e->x, e->y};
	g_array_append_val(p->pts, pt);
	gtk_widget_queue_draw(w);
	return TRUE;
}

static gboolean pad_release(GtkWidget *w, GdkEventButton *e, SigPad *p)
{
	(void)w; (void)e;
	p->down = FALSE;
	MkPt gap = {NAN, NAN};
	g_array_append_val(p->pts, gap);
	return TRUE;
}

static void pad_clear(GtkButton *b, SigPad *p)
{
	(void)b;
	g_array_set_size(p->pts, 0);
	gtk_widget_queue_draw(GTK_WIDGET(g_object_get_data(G_OBJECT(b), "pad")));
}

/* Draw a signature with the trackpad; it's kept, made 1 wide. */
static gboolean make_signature(Markup *m)
{
	GtkWidget *d = gtk_dialog_new_with_buttons("Create a Signature", m->parent,
						   GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "_Cancel", GTK_RESPONSE_CANCEL, "_Done", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	SigPad p = {g_array_new(FALSE, FALSE, sizeof(MkPt)), FALSE};
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(box), 12);
	GtkWidget *l = gtk_label_new("Sign your name on the trackpad, with the button held, above the line.");
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	GtkWidget *pad = gtk_drawing_area_new();
	gtk_widget_set_size_request(pad, 440, 170);
	gtk_widget_add_events(pad, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK);
	g_signal_connect(pad, "draw", G_CALLBACK(pad_draw), &p);
	g_signal_connect(pad, "button-press-event", G_CALLBACK(pad_press), &p);
	g_signal_connect(pad, "motion-notify-event", G_CALLBACK(pad_motion), &p);
	g_signal_connect(pad, "button-release-event", G_CALLBACK(pad_release), &p);
	GtkWidget *frame = gtk_frame_new(NULL);
	gtk_container_add(GTK_CONTAINER(frame), pad);
	GtkWidget *clear = gtk_button_new_with_label("Clear");
	g_object_set_data(G_OBJECT(clear), "pad", pad);
	g_signal_connect(clear, "clicked", G_CALLBACK(pad_clear), &p);
	gtk_widget_set_can_focus(clear, FALSE);         /* Return is Done */
	gtk_widget_set_halign(clear, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), frame, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), clear, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), box);
	gtk_widget_show_all(box);
	gboolean made = FALSE;
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT && p.pts->len > 2) {
		double a = G_MAXDOUBLE, b = G_MAXDOUBLE, c = -G_MAXDOUBLE, e = -G_MAXDOUBLE;
		for (guint i = 0; i < p.pts->len; i++) {
			MkPt pt = g_array_index(p.pts, MkPt, i);
			if (isnan(pt.x))
				continue;
			a = MIN(a, pt.x); b = MIN(b, pt.y); c = MAX(c, pt.x); e = MAX(e, pt.y);
		}
		double w = MAX(c - a, 1);
		for (guint i = 0; i < p.pts->len; i++) {
			MkPt *pt = &g_array_index(p.pts, MkPt, i);
			if (!isnan(pt->x)) {
				pt->x = (pt->x - a) / w;
				pt->y = (pt->y - b) / w;
			}
		}
		g_ptr_array_add(m->sigs, g_array_ref(p.pts));
		m->sig_chosen = (int)m->sigs->len - 1;
		sigs_save(m);
		made = TRUE;
	}
	g_array_unref(p.pts);
	gtk_widget_destroy(d);
	return made;
}

/* ---- The toolbar's glyphs ---- */

static gboolean draw_glyph(GtkWidget *w, cairo_t *cr, gpointer data)
{
	Markup *m = g_object_get_data(G_OBJECT(w), "markup");
	int kind = GPOINTER_TO_INT(data);
	double s = MIN(gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	GdkRGBA fg;
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
	cairo_translate(cr, (gtk_widget_get_allocated_width(w) - s) / 2, (gtk_widget_get_allocated_height(w) - s) / 2);
	cairo_scale(cr, s / 16, s / 16);
	gdk_cairo_set_source_rgba(cr, &fg);
	cairo_set_line_width(cr, 1.3);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	switch (kind) {
	case T_SELECT:
		cairo_move_to(cr, 4, 2); cairo_line_to(cr, 4, 13); cairo_line_to(cr, 7, 10); cairo_line_to(cr, 9.5, 14.5);
		cairo_line_to(cr, 11, 13.8); cairo_line_to(cr, 8.6, 9.4); cairo_line_to(cr, 12.5, 9.4); cairo_close_path(cr);
		cairo_stroke(cr);
		break;
	case T_PEN:
		cairo_move_to(cr, 2, 14); cairo_curve_to(cr, 5, 6, 8, 14, 10, 8); cairo_stroke(cr);
		cairo_move_to(cr, 9, 9); cairo_line_to(cr, 14, 2.5); cairo_stroke(cr);
		break;
	case T_HIGHLIGHT:
		cairo_move_to(cr, 3, 13); cairo_line_to(cr, 5, 9); cairo_line_to(cr, 11, 3); cairo_line_to(cr, 13.5, 5.5);
		cairo_line_to(cr, 7.5, 11.5); cairo_line_to(cr, 3, 13); cairo_stroke(cr);
		cairo_move_to(cr, 2, 15); cairo_line_to(cr, 14, 15); cairo_stroke(cr);
		break;
	case T_RECT:
		cairo_rectangle(cr, 2, 3.5, 9, 7); cairo_stroke(cr);
		cairo_arc(cr, 10.5, 10.5, 3.8, 0, 2 * G_PI); cairo_stroke(cr);
		break;
	case T_TEXT:
		cairo_rectangle(cr, 1.5, 1.5, 13, 13); cairo_stroke(cr);
		cairo_move_to(cr, 4.5, 4.5); cairo_line_to(cr, 11.5, 4.5); cairo_move_to(cr, 8, 4.5); cairo_line_to(cr, 8, 12);
		cairo_stroke(cr);
		break;
	case T_SIGN:
		cairo_move_to(cr, 1.5, 11); cairo_curve_to(cr, 4, 1, 6, 15, 8, 7); cairo_curve_to(cr, 9, 4, 10, 13, 14.5, 9);
		cairo_stroke(cr);
		cairo_move_to(cr, 1.5, 14.5); cairo_line_to(cr, 14.5, 14.5); cairo_stroke(cr);
		break;
	case T_CROP:
		cairo_move_to(cr, 4, 1); cairo_line_to(cr, 4, 12); cairo_line_to(cr, 15, 12);
		cairo_move_to(cr, 1, 4); cairo_line_to(cr, 12, 4); cairo_line_to(cr, 12, 15);
		cairo_stroke(cr);
		break;
	case 100:       /* rotate */
		cairo_arc(cr, 8, 9, 5, -G_PI * .9, G_PI * .6); cairo_stroke(cr);
		cairo_move_to(cr, 1.5, 4); cairo_line_to(cr, 3.2, 7.6); cairo_line_to(cr, 6.6, 5.4); cairo_stroke(cr);
		break;
	case 101:       /* size */
		cairo_rectangle(cr, 1.5, 6.5, 8, 8); cairo_stroke(cr);
		cairo_move_to(cr, 8, 8); cairo_line_to(cr, 14, 2); cairo_move_to(cr, 9.5, 2); cairo_line_to(cr, 14, 2);
		cairo_line_to(cr, 14, 6.5); cairo_stroke(cr);
		break;
	case 102:       /* line widths */
		for (int i = 0; i < 3; i++) {
			cairo_set_line_width(cr, .8 + i * 1.1);
			cairo_move_to(cr, 2, 4 + i * 4.5); cairo_line_to(cr, 14, 4 + i * 4.5); cairo_stroke(cr);
		}
		break;
	case 103:       /* the colour */
		if (m)
			gdk_cairo_set_source_rgba(cr, &m->colour);
		cairo_rectangle(cr, 2, 2, 12, 12);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, .35);
		cairo_set_line_width(cr, .8);
		cairo_stroke(cr);
		break;
	case 104:       /* undo */
		cairo_move_to(cr, 5, 3); cairo_line_to(cr, 2, 6); cairo_line_to(cr, 5, 9); cairo_stroke(cr);
		cairo_move_to(cr, 2, 6); cairo_line_to(cr, 10, 6); cairo_curve_to(cr, 16, 6, 16, 14, 10, 14);
		cairo_line_to(cr, 6, 14); cairo_stroke(cr);
		break;
	}
	return TRUE;
}

static GtkWidget *glyph(Markup *m, int kind)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, 16, 16);
	g_object_set_data(G_OBJECT(d), "markup", m);
	g_signal_connect(d, "draw", G_CALLBACK(draw_glyph), GINT_TO_POINTER(kind));
	return d;
}

/* ---- The toolbar ---- */

static void sync_tools(Markup *m)
{
	m->syncing = TRUE;
	for (int t = 0; t < T_COUNT; t++)
		if (m->tool[t])
			gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(m->tool[t]), m->tool_now == (MkTool)t ||
						     (t == T_RECT && m->tool_now >= T_RECT && m->tool_now <= T_ARROW));
	m->syncing = FALSE;
	gtk_widget_set_sensitive(m->crop_btn, m->have_crop);
}

void markup_set_tool(Markup *m, MkTool t)
{
	m->tool_now = t;
	m->sel = NULL;
	if (t != T_CROP)
		m->have_crop = FALSE;
	sync_tools(m);
	if (m->h.redraw)
		m->h.redraw(m->data);
}

MkTool markup_tool(Markup *m) { return m->tool_now; }

static void on_tool(GtkToggleButton *b, Markup *m)
{
	if (m->syncing)
		return;
	MkTool t = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "tool"));
	if (t == T_RECT)
		t = m->shape_tool;
	if (!gtk_toggle_button_get_active(b) && m->tool_now == t)
		t = T_SELECT;
	if (t == T_SIGN && (!m->sigs->len) && !make_signature(m))
		t = T_SELECT;
	markup_set_tool(m, t);
}

static void on_shape_item(GtkMenuItem *i, Markup *m)
{
	m->shape_tool = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(i), "tool"));
	markup_set_tool(m, m->shape_tool);
}

static void on_sign_item(GtkMenuItem *i, Markup *m)
{
	int n = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(i), "sig"));
	if (n < 0 && !make_signature(m))
		return;
	if (n >= 0)
		m->sig_chosen = n;
	markup_set_tool(m, T_SIGN);
}

static void popup_below(GtkWidget *menu, GtkWidget *b)
{
	gtk_widget_show_all(menu);
	g_signal_connect(menu, "deactivate", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(menu), b, GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

static void on_shapes_menu(GtkButton *b, Markup *m)
{
	GtkWidget *menu = gtk_menu_new();
	static const char *names[] = {"Rectangle", "Oval", "Line", "Arrow"};
	for (int t = T_RECT; t <= T_ARROW; t++) {
		GtkWidget *i = gtk_menu_item_new_with_label(names[t - T_RECT]);
		g_object_set_data(G_OBJECT(i), "tool", GINT_TO_POINTER(t));
		g_signal_connect(i, "activate", G_CALLBACK(on_shape_item), m);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	}
	popup_below(menu, GTK_WIDGET(b));
}

static gboolean draw_sig_item(GtkWidget *w, cairo_t *cr, GArray *pts)
{
	int wd = gtk_widget_get_allocated_width(w), ht = gtk_widget_get_allocated_height(w);
	MkShape s = {T_SIGN, {0, 0, 0, 1}, 1.4 / (wd - 8), pts, 0, 0, 0, 0, NULL, 0};
	cairo_translate(cr, 4, 4);
	cairo_scale(cr, wd - 8, wd - 8);
	(void)ht;
	mk_shape_draw(cr, &s);
	return TRUE;
}

static void on_sign_menu(GtkButton *b, Markup *m)
{
	GtkWidget *menu = gtk_menu_new();
	for (guint n = 0; n < m->sigs->len; n++) {
		GtkWidget *i = gtk_menu_item_new();
		GtkWidget *d = gtk_drawing_area_new();
		gtk_widget_set_size_request(d, 150, 50);
		g_signal_connect(d, "draw", G_CALLBACK(draw_sig_item), m->sigs->pdata[n]);
		gtk_container_add(GTK_CONTAINER(i), d);
		g_object_set_data(G_OBJECT(i), "sig", GINT_TO_POINTER(n));
		g_signal_connect(i, "activate", G_CALLBACK(on_sign_item), m);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	}
	if (m->sigs->len)
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
	GtkWidget *i = gtk_menu_item_new_with_label("Create Signature…");
	g_object_set_data(G_OBJECT(i), "sig", GINT_TO_POINTER(-1));
	g_signal_connect(i, "activate", G_CALLBACK(on_sign_item), m);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	popup_below(menu, GTK_WIDGET(b));
}

static void on_colour_item(GtkMenuItem *i, Markup *m)
{
	gdk_rgba_parse(&m->colour, g_object_get_data(G_OBJECT(i), "colour"));
	gtk_widget_queue_draw(m->swatch);
	/* The shape chosen takes the colour too. */
	if (m->sel) {
		m->sel->colour = m->colour;
		if (m->h.redraw)
			m->h.redraw(m->data);
	}
}

static gboolean draw_swatch(GtkWidget *w, cairo_t *cr, const char *c)
{
	GdkRGBA rgba;
	gdk_rgba_parse(&rgba, c);
	int wd = gtk_widget_get_allocated_width(w), ht = gtk_widget_get_allocated_height(w);
	gdk_cairo_set_source_rgba(cr, &rgba);
	cairo_rectangle(cr, 2, 2, wd - 4, ht - 4);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .3);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	return TRUE;
}

static void on_colour_menu(GtkButton *b, Markup *m)
{
	GtkWidget *menu = gtk_menu_new();
	for (int i = 0; i < 8; i++) {
		GtkWidget *it = gtk_menu_item_new();
		GtkWidget *d = gtk_drawing_area_new();
		gtk_widget_set_size_request(d, 22, 18);
		g_signal_connect(d, "draw", G_CALLBACK(draw_swatch), (gpointer)colour_names[i]);
		gtk_container_add(GTK_CONTAINER(it), d);
		g_object_set_data(G_OBJECT(it), "colour", (gpointer)colour_names[i]);
		g_signal_connect(it, "activate", G_CALLBACK(on_colour_item), m);
		gtk_menu_attach(GTK_MENU(menu), it, i % 4, i % 4 + 1, i / 4, i / 4 + 1);
	}
	popup_below(menu, GTK_WIDGET(b));
}

static gboolean draw_width_item(GtkWidget *w, cairo_t *cr, gpointer data)
{
	int i = GPOINTER_TO_INT(data);
	GdkRGBA fg;
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
	gdk_cairo_set_source_rgba(cr, &fg);
	cairo_set_line_width(cr, widths[i]);
	int ht = gtk_widget_get_allocated_height(w);
	cairo_move_to(cr, 4, ht / 2.0);
	cairo_line_to(cr, gtk_widget_get_allocated_width(w) - 4, ht / 2.0);
	cairo_stroke(cr);
	return TRUE;
}

static void on_width_item(GtkMenuItem *i, Markup *m)
{
	m->width_i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(i), "width"));
}

static void on_width_menu(GtkButton *b, Markup *m)
{
	GtkWidget *menu = gtk_menu_new();
	for (int i = 0; i < 4; i++) {
		GtkWidget *it = gtk_menu_item_new();
		GtkWidget *d = gtk_drawing_area_new();
		gtk_widget_set_size_request(d, 70, 16);
		g_signal_connect(d, "draw", G_CALLBACK(draw_width_item), GINT_TO_POINTER(i));
		gtk_container_add(GTK_CONTAINER(it), d);
		g_object_set_data(G_OBJECT(it), "width", GINT_TO_POINTER(i));
		g_signal_connect(it, "activate", G_CALLBACK(on_width_item), m);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), it);
	}
	popup_below(menu, GTK_WIDGET(b));
}

static void on_rotate(GtkButton *b, Markup *m) { (void)b; if (m->h.rotate) m->h.rotate(m->data); }
static void on_size(GtkButton *b, Markup *m) { (void)b; if (m->h.size) m->h.size(m->data); }
static void on_done(GtkButton *b, Markup *m) { (void)b; if (m->h.done) m->h.done(m->data); }
static void on_duplicate(GtkButton *b, Markup *m) { (void)b; if (m->h.duplicate) m->h.duplicate(m->data); }
static void on_undo(GtkButton *b, Markup *m) { (void)b; if (m->h.undo) m->h.undo(m->data); }

static void on_crop(GtkButton *b, Markup *m)
{
	(void)b;
	if (!m->have_crop || !m->h.crop)
		return;
	m->have_crop = FALSE;
	m->h.crop(m->data, m->crop_page, MIN(m->c0x, m->c1x), MIN(m->c0y, m->c1y), MAX(m->c0x, m->c1x), MAX(m->c0y, m->c1y));
	markup_set_tool(m, T_SELECT);
}

static GtkWidget *bar_button(Markup *m, int kind, const char *tip, gboolean toggle, GCallback cb)
{
	GtkWidget *b = toggle ? gtk_toggle_button_new() : gtk_button_new();
	gtk_container_add(GTK_CONTAINER(b), glyph(m, kind));
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	if (toggle)
		g_object_set_data(G_OBJECT(b), "tool", GINT_TO_POINTER(kind));
	g_signal_connect(b, toggle ? "toggled" : "clicked", cb, m);
	return b;
}

/* A tool and the little menu beside it (shapes, signatures). */
static GtkWidget *with_menu(GtkWidget *b, GCallback menu_cb, Markup *m, const char *tip)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "linked");
	GtkWidget *more = gtk_button_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_MENU);
	gtk_widget_set_tooltip_text(more, tip);
	gtk_widget_set_focus_on_click(more, FALSE);
	gtk_style_context_add_class(gtk_widget_get_style_context(more), "more");
	g_signal_connect(more, "clicked", menu_cb, m);
	gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), more, FALSE, FALSE, 0);
	return box;
}

static GtkWidget *gap(void)
{
	GtkWidget *s = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
	gtk_widget_set_margin_start(s, 4);
	gtk_widget_set_margin_end(s, 4);
	return s;
}

Markup *markup_new(GtkWindow *parent, const MarkupHooks *hooks, gpointer data)
{
	Markup *m = g_new0(Markup, 1);
	m->parent = parent;
	m->h = *hooks;
	m->data = data;
	m->shapes = g_ptr_array_new_with_free_func((GDestroyNotify)mk_shape_free);
	m->shape_tool = T_RECT;
	m->width_i = 1;
	gdk_rgba_parse(&m->colour, colour_names[1]);
	sigs_load(m);

	GtkWidget *bar = m->bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "markup-bar");
	m->tool[T_SELECT] = bar_button(m, T_SELECT, "Select and move (or pick out text)", TRUE, G_CALLBACK(on_tool));
	m->tool[T_PEN] = bar_button(m, T_PEN, "Sketch", TRUE, G_CALLBACK(on_tool));
	m->tool[T_HIGHLIGHT] = bar_button(m, T_HIGHLIGHT, "Highlight", TRUE, G_CALLBACK(on_tool));
	m->tool[T_RECT] = bar_button(m, T_RECT, "Shapes", TRUE, G_CALLBACK(on_tool));
	m->tool[T_TEXT] = bar_button(m, T_TEXT, "Text", TRUE, G_CALLBACK(on_tool));
	m->tool[T_SIGN] = bar_button(m, T_SIGN, "Sign", TRUE, G_CALLBACK(on_tool));
	m->tool[T_CROP] = bar_button(m, T_CROP, "Choose a part to crop to", TRUE, G_CALLBACK(on_tool));
	gtk_box_pack_start(GTK_BOX(bar), m->tool[T_SELECT], FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), m->tool[T_PEN], FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), m->tool[T_HIGHLIGHT], FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), with_menu(m->tool[T_RECT], G_CALLBACK(on_shapes_menu), m,
						   "Rectangle, oval, line or arrow"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), m->tool[T_TEXT], FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), with_menu(m->tool[T_SIGN], G_CALLBACK(on_sign_menu), m,
						   "Signatures"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), gap(), FALSE, FALSE, 0);
	m->width_btn = bar_button(m, 102, "Line width", FALSE, G_CALLBACK(on_width_menu));
	m->colour_btn = bar_button(m, 103, "Colour", FALSE, G_CALLBACK(on_colour_menu));
	m->swatch = gtk_bin_get_child(GTK_BIN(m->colour_btn));
	gtk_box_pack_start(GTK_BOX(bar), m->width_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), m->colour_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), gap(), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), bar_button(m, 100, "Rotate left", FALSE, G_CALLBACK(on_rotate)), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), m->tool[T_CROP], FALSE, FALSE, 0);
	m->crop_btn = gtk_button_new_with_label("Crop");
	gtk_widget_set_tooltip_text(m->crop_btn, "Crop to the part chosen (Cmd-K)");
	g_signal_connect(m->crop_btn, "clicked", G_CALLBACK(on_crop), m);
	gtk_widget_set_valign(m->crop_btn, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(bar), m->crop_btn, FALSE, FALSE, 0);
	if (m->h.size) {
		m->size_btn = bar_button(m, 101, "Adjust size", FALSE, G_CALLBACK(on_size));
		gtk_box_pack_start(GTK_BOX(bar), m->size_btn, FALSE, FALSE, 0);
	}
	GtkWidget *done = gtk_button_new_with_label("Done");
	gtk_widget_set_valign(done, GTK_ALIGN_CENTER);
	gtk_style_context_add_class(gtk_widget_get_style_context(done), "suggested-action");
	g_signal_connect(done, "clicked", G_CALLBACK(on_done), m);
	gtk_box_pack_end(GTK_BOX(bar), done, FALSE, FALSE, 0);
	if (m->h.duplicate) {
		GtkWidget *dup = gtk_button_new_with_label("Duplicate");
		gtk_widget_set_tooltip_text(dup, "Save the marked-up copy beside the original, which stays as it was");
		gtk_widget_set_valign(dup, GTK_ALIGN_CENTER);
		g_signal_connect(dup, "clicked", G_CALLBACK(on_duplicate), m);
		gtk_box_pack_end(GTK_BOX(bar), dup, FALSE, FALSE, 0);
	}
	m->undo_btn = bar_button(m, 104, "Undo (Cmd-Z)", FALSE, G_CALLBACK(on_undo));
	gtk_box_pack_end(GTK_BOX(bar), m->undo_btn, FALSE, FALSE, 0);
	gtk_widget_show_all(bar);
	m->tool_now = T_SELECT;         /* (no redraw: whoever made it isn't ready yet) */
	sync_tools(m);
	markup_set_can_undo(m, FALSE);
	return m;
}

void markup_free(Markup *m)
{
	if (!m)
		return;
	g_ptr_array_unref(m->shapes);
	g_ptr_array_unref(m->sigs);
	mk_shape_free(m->cur);
	g_free(m);
}

GtkWidget *markup_bar(Markup *m) { return m->bar; }

void markup_sign(Markup *m)
{
	if (m->sigs->len || make_signature(m))
		markup_set_tool(m, T_SIGN);
}

void markup_set_can_undo(Markup *m, gboolean can)
{
	m->can_undo = can;
	gtk_widget_set_sensitive(m->undo_btn, can || m->shapes->len);
}

/* ---- The pointer ---- */

static MkShape *hit(Markup *m, int page, double x, double y)
{
	double slop = 4 / MAX(m->scale, .01);
	for (guint i = m->shapes->len; i-- > 0;) {
		MkShape *s = m->shapes->pdata[i];
		double a, b, c, d;
		mk_shape_bounds(s, &a, &b, &c, &d);
		if (s->page == page && x >= a - slop && x <= c + slop && y >= b - slop && y <= d + slop)
			return s;
	}
	return NULL;
}

static void ask_text(Markup *m, int page, double x, double y)
{
	GtkWidget *d = gtk_dialog_new_with_buttons("Text", m->parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "_Cancel", GTK_RESPONSE_CANCEL, "_Add", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(e), 32);
	gtk_entry_set_placeholder_text(GTK_ENTRY(e), "Type the words to put here");
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_container_set_border_width(GTK_CONTAINER(box), 12);
	gtk_box_pack_start(GTK_BOX(box), e, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), box);
	gtk_widget_show_all(box);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT && *gtk_entry_get_text(GTK_ENTRY(e))) {
		MkShape *s = mk_shape_new(T_TEXT, page);
		s->colour = m->colour;
		/* Text that reads well at this zoom: 12, 16, 22 or 30 pixels on screen. */
		static const double sizes[4] = {12, 16, 22, 30};
		s->width = sizes[m->width_i] / MAX(m->scale, .01);
		s->x0 = x;
		s->y0 = y;
		s->text = g_strdup(gtk_entry_get_text(GTK_ENTRY(e)));
		if (!m->h.finished || !m->h.finished(m->data, s)) {
			g_ptr_array_add(m->shapes, s);
			markup_set_can_undo(m, m->can_undo);
		} else {
			mk_shape_free(s);
		}
	}
	gtk_widget_destroy(d);
	if (m->h.redraw)
		m->h.redraw(m->data);
}

static void place_signature(Markup *m, int page, double x, double y)
{
	if (m->sig_chosen < 0 || m->sig_chosen >= (int)m->sigs->len)
		return;
	GArray *src = m->sigs->pdata[m->sig_chosen];
	MkShape *s = mk_shape_new(T_SIGN, page);
	s->colour = (GdkRGBA){0, 0, 0, 1};
	double w = 170 / MAX(m->scale, .01);
	s->width = 1.8 / MAX(m->scale, .01);
	for (guint i = 0; i < src->len; i++) {
		MkPt p = g_array_index(src, MkPt, i);
		if (!isnan(p.x)) {
			p.x = x - w / 2 + p.x * w;
			p.y = y - w * .15 + p.y * w;
		}
		g_array_append_val(s->pts, p);
	}
	if (!m->h.finished || !m->h.finished(m->data, s)) {
		g_ptr_array_add(m->shapes, s);
		m->sel = s;
	} else {
		mk_shape_free(s);
	}
	markup_set_tool(m, T_SELECT);
	markup_set_can_undo(m, m->can_undo);
}

gboolean markup_press(Markup *m, int page, double x, double y, double scale)
{
	m->page = page;
	m->scale = scale;
	m->ax = m->mx = x;
	m->ay = m->my = y;
	switch (m->tool_now) {
	case T_SELECT:
		m->sel = hit(m, page, x, y);
		if (m->h.redraw)
			m->h.redraw(m->data);
		return m->sel != NULL;
	case T_TEXT:
		ask_text(m, page, x, y);
		return TRUE;
	case T_SIGN:
		place_signature(m, page, x, y);
		return TRUE;
	case T_CROP:
		m->have_crop = TRUE;
		m->crop_page = page;
		m->c0x = m->c1x = x;
		m->c0y = m->c1y = y;
		sync_tools(m);
		return TRUE;
	default:
		break;
	}
	mk_shape_free(m->cur);
	m->cur = mk_shape_new(m->tool_now, page);
	m->cur->colour = m->colour;
	m->cur->width = (m->tool_now == T_HIGHLIGHT ? 16 : widths[m->width_i]) / MAX(scale, .01);
	if (m->tool_now == T_HIGHLIGHT)
		gdk_rgba_parse(&m->cur->colour, "#fdd835");     /* a highlighter is yellow */
	MkPt p = {x, y};
	g_array_append_val(m->cur->pts, p);
	m->cur->x0 = m->cur->x1 = x;
	m->cur->y0 = m->cur->y1 = y;
	return TRUE;
}

void markup_drag(Markup *m, double x, double y)
{
	if (m->tool_now == T_SELECT && m->sel) {
		mk_shape_move(m->sel, x - m->mx, y - m->my);
		m->mx = x;
		m->my = y;
	} else if (m->tool_now == T_CROP && m->have_crop) {
		m->c1x = x;
		m->c1y = y;
	} else if (m->cur) {
		MkPt last = g_array_index(m->cur->pts, MkPt, m->cur->pts->len - 1);
		if (hypot(x - last.x, y - last.y) * m->scale >= 1.5) {
			MkPt p = {x, y};
			g_array_append_val(m->cur->pts, p);
		}
		m->cur->x1 = x;
		m->cur->y1 = y;
	} else {
		return;
	}
	if (m->h.redraw)
		m->h.redraw(m->data);
}

void markup_release(Markup *m, double x, double y)
{
	markup_drag(m, x, y);
	MkShape *s = m->cur;
	m->cur = NULL;
	if (!s)
		return;
	double a, b, c, d;
	mk_shape_bounds(s, &a, &b, &c, &d);
	gboolean tiny = (c - a) * m->scale < 3 && (d - b) * m->scale < 3 && s->kind != T_PEN;
	if (tiny) {
		mk_shape_free(s);
	} else if (s->kind == T_HIGHLIGHT && m->h.highlight &&
		   m->h.highlight(m->data, s->page, m->ax, m->ay, x, y, &s->colour)) {
		/* Over text: highlighted as text (a PDF's own highlight), not drawn. */
		mk_shape_free(s);
	} else if (m->h.finished && m->h.finished(m->data, s)) {
		mk_shape_free(s);
	} else {
		g_ptr_array_add(m->shapes, s);
	}
	markup_set_can_undo(m, m->can_undo);
	if (m->h.redraw)
		m->h.redraw(m->data);
}

gboolean markup_key(Markup *m, GdkEventKey *e)
{
	if ((e->keyval == GDK_KEY_Delete || e->keyval == GDK_KEY_BackSpace) && m->sel) {
		g_ptr_array_remove(m->shapes, m->sel);
		m->sel = NULL;
		markup_set_can_undo(m, m->can_undo);
		if (m->h.redraw)
			m->h.redraw(m->data);
		return TRUE;
	}
	if (e->keyval == GDK_KEY_Escape && m->tool_now != T_SELECT) {
		markup_set_tool(m, T_SELECT);
		return TRUE;
	}
	if ((e->keyval == GDK_KEY_k || e->keyval == GDK_KEY_K) && (e->state & (GDK_CONTROL_MASK | GDK_SUPER_MASK | GDK_MOD4_MASK)) &&
	    m->have_crop) {
		on_crop(NULL, m);
		return TRUE;
	}
	return FALSE;
}

void markup_draw(Markup *m, cairo_t *cr, int page, double scale)
{
	for (guint i = 0; i < m->shapes->len; i++) {
		MkShape *s = m->shapes->pdata[i];
		if (s->page == page)
			mk_shape_draw(cr, s);
	}
	if (m->cur && m->cur->page == page)
		mk_shape_draw(cr, m->cur);
	if (m->sel && m->sel->page == page) {
		double a, b, c, d;
		mk_shape_bounds(m->sel, &a, &b, &c, &d);
		double px = 1 / MAX(scale, .01), dash = 4 * px;
		cairo_save(cr);
		cairo_set_line_width(cr, px);
		cairo_set_dash(cr, &dash, 1, 0);
		GdkRGBA accent = {.04, .47, .94, 1};   /* (the accent, as the theme has it) */
		gtk_style_context_lookup_color(gtk_widget_get_style_context(GTK_WIDGET(m->parent)), "g4_accent", &accent);
		gdk_cairo_set_source_rgba(cr, &accent);
		cairo_rectangle(cr, a - 3 * px, b - 3 * px, c - a + 6 * px, d - b + 6 * px);
		cairo_stroke(cr);
		cairo_restore(cr);
	}
	if (m->have_crop && m->crop_page == page && m->tool_now == T_CROP) {
		double px = 1 / MAX(scale, .01);
		double a = MIN(m->c0x, m->c1x), b = MIN(m->c0y, m->c1y), w = fabs(m->c1x - m->c0x), h = fabs(m->c1y - m->c0y);
		cairo_save(cr);
		double x1, y1, x2, y2;
		cairo_clip_extents(cr, &x1, &y1, &x2, &y2);
		cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
		cairo_rectangle(cr, x1, y1, x2 - x1, y2 - y1);
		cairo_rectangle(cr, a, b, w, h);
		cairo_set_source_rgba(cr, 0, 0, 0, .45);
		cairo_fill(cr);
		cairo_set_line_width(cr, 1.5 * px);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_rectangle(cr, a, b, w, h);
		cairo_stroke(cr);
		cairo_restore(cr);
	}
}

GPtrArray *markup_shapes(Markup *m) { return m->shapes; }

void markup_clear(Markup *m)
{
	g_ptr_array_set_size(m->shapes, 0);
	m->sel = NULL;
	m->have_crop = FALSE;
	markup_set_can_undo(m, FALSE);
}

void markup_transform(Markup *m, void (*fn)(double *x, double *y, gpointer d), gpointer d, double width_scale)
{
	for (guint i = 0; i < m->shapes->len; i++) {
		MkShape *s = m->shapes->pdata[i];
		for (guint k = 0; k < s->pts->len; k++) {
			MkPt *p = &g_array_index(s->pts, MkPt, k);
			if (!isnan(p->x))
				fn(&p->x, &p->y, d);
		}
		fn(&s->x0, &s->y0, d);
		fn(&s->x1, &s->y1, d);
		s->width *= width_scale;
		if (s->kind == T_TEXT) {
			/* Text stays upright: its corner is the top left of where it went. */
			double a = MIN(s->x0, s->x1), b = MIN(s->y0, s->y1);
			s->x1 = s->x0 = a;
			s->y1 = s->y0 = b;
		}
	}
}

gboolean markup_undo_shape(Markup *m)
{
	if (!m->shapes->len)
		return FALSE;
	if (m->sel == m->shapes->pdata[m->shapes->len - 1])
		m->sel = NULL;
	g_ptr_array_remove_index(m->shapes, m->shapes->len - 1);
	markup_set_can_undo(m, m->can_undo);
	if (m->h.redraw)
		m->h.redraw(m->data);
	return TRUE;
}

GPtrArray *markup_save_shapes(Markup *m)
{
	GPtrArray *a = g_ptr_array_new_with_free_func((GDestroyNotify)mk_shape_free);
	for (guint i = 0; i < m->shapes->len; i++)
		g_ptr_array_add(a, mk_shape_copy(m->shapes->pdata[i]));
	return a;
}

void markup_restore_shapes(Markup *m, GPtrArray *shapes)
{
	g_ptr_array_set_size(m->shapes, 0);
	m->sel = NULL;
	for (guint i = 0; shapes && i < shapes->len; i++)
		g_ptr_array_add(m->shapes, mk_shape_copy(shapes->pdata[i]));
	markup_set_can_undo(m, m->can_undo);
	if (m->h.redraw)
		m->h.redraw(m->data);
}
