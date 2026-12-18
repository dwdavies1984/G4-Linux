/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Voice Memos' window, laid out as the Mac's: the recordings down the left (name, date,
 * length) with the round red record button under them; on the right the recording
 * chosen: its name (click to rename), its waveform scrolling past a red playhead with
 * the seconds under it (drag it to scrub), the whole recording small below that (click
 * or drag to go anywhere; in Trim, its yellow handles choose the part to keep), the time
 * big, and the buttons: back 15 seconds, play, ahead 15 seconds.
 *
 * Recording turns the right side into the recorder: the waveform as it comes, the time,
 * Pause and Done. The waveform canvases are dark in any look, as the Mac's are. */
#include "voicememos.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"
#include "g4glass.h"
#include "g4frame.h"

#include <glib/gstdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PX_PER_SEC 100.0        /* the big waveform's scale */
#define BAR_SECS 0.04           /* a bar every 4 pixels: two of the waveform's points */
#define RULER 22

typedef enum { M_IDLE, M_RECORD, M_TRIM } Mode;

typedef struct {
	GtkApplication *app;
	GtkWindow *win;
	GtkWidget *list, *search, *list_stack, *record, *pane_stack;
	GtkWidget *title, *date, *wave, *strip, *time, *controls;
	GtkWidget *b_back, *b_play, *b_fwd, *b_pause, *b_done, *b_trim, *b_delete, *b_cancel, *b_apply;
	GPtrArray *memos;
	Memo *cur;
	Player *player;
	Recorder *rec;
	char *rec_name, *rec_part;
	gint64 rec_started;
	GByteArray *rec_peaks;
	Mode mode;
	double pos, trim_a, trim_b;
	int drag;                       /* 1 the waveform, 2 the strip, 3 and 4 the trim's handles */
	double drag_x, drag_pos;
	guint tick;
	GQueue reading;                 /* paths whose waveform is to be read */
	gboolean decoding, trimming, quit_after, filling;
} Win;

static Win w;

static void fill_list(const char *select);
static void show_memo(Memo *m);
static void update_controls(void);

/* ---- Small things ---- */

static void add_class(GtkWidget *wd, const char *c) { gtk_style_context_add_class(gtk_widget_get_style_context(wd), c); }

static void tell(const char *what, const char *why)
{
	GtkWidget *m = gtk_message_dialog_new(w.win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", what);
	if (why)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", why);
	gtk_window_set_title(GTK_WINDOW(m), "Voice Memos");
	gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
}

static double secs_of(gint64 samples) { return (double)samples / RATE; }

static double duration(void)
{
	if (w.mode == M_RECORD && w.rec)
		return secs_of(recorder_samples(w.rec));
	if (w.cur && w.cur->samples)
		return secs_of(w.cur->samples);
	if (w.cur && w.cur->peaks)
		return (double)w.cur->peaks->len / PEAK_RATE;
	return 0;
}

static char *length_text(double s)
{
	int t = (int)(s + .5);
	return t >= 3600 ? g_strdup_printf("%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60)
			 : g_strdup_printf("%d:%02d", t / 60, t % 60);
}

static char *date_text(gint64 t, gboolean with_time)
{
	g_autoptr(GDateTime) d = g_date_time_new_from_unix_local(t);
	g_autoptr(GDateTime) n = g_date_time_new_now_local();
	if (!d)
		return g_strdup("");
	gboolean today = g_date_time_get_year(d) == g_date_time_get_year(n) &&
			 g_date_time_get_day_of_year(d) == g_date_time_get_day_of_year(n);
	if (with_time)
		return g_date_time_format(d, "%-e %B %Y at %-l:%M %p");
	return today ? g_date_time_format(d, "%-l:%M %p") : g_date_time_format(d, "%-e %b %Y");
}

static void set_time_label(double s)
{
	if (w.trimming)
		return;
	if (s < 0)
		s = 0;
	int cs = (int)(s * 100 + .5);
	char buf[32];
	if (cs >= 360000)
		g_snprintf(buf, sizeof buf, "%d:%02d:%02d.%02d", cs / 360000, cs / 6000 % 60, cs / 100 % 60, cs % 100);
	else
		g_snprintf(buf, sizeof buf, "%02d:%02d.%02d", cs / 6000, cs / 100 % 60, cs % 100);
	gtk_label_set_text(GTK_LABEL(w.time), buf);
}

static GByteArray *shown_peaks(void)
{
	if (w.mode == M_RECORD)
		return w.rec_peaks;
	return w.cur ? w.cur->peaks : NULL;
}

/* ---- Drawing ---- */

static void rounded(cairo_t *cr, double x, double y, double wd, double ht, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + wd - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + wd - r, y + ht - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + ht - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

/* A point's height, 0 to 1: the square root, so a quiet voice still shows. */
static double level(GByteArray *p, guint i, guint n)
{
	guint8 m = 0;
	for (guint k = i; k < i + n && k < p->len; k++)
		m = MAX(m, p->data[k]);
	return sqrt(m / 255.0);
}

static const double RED[3] = {.93, .27, .22};

static gboolean draw_wave(GtkWidget *da, cairo_t *cr, gpointer u)
{
	(void)u;
	int wd = gtk_widget_get_allocated_width(da), ht = gtk_widget_get_allocated_height(da);
	rounded(cr, 0, 0, wd, ht, 8);
	cairo_set_source_rgb(cr, .1, .1, .11);
	cairo_fill(cr);
	cairo_rectangle(cr, 0, 0, wd, ht - RULER);
	cairo_set_source_rgb(cr, .14, .14, .15);
	cairo_fill(cr);
	double cx = wd / 2.0, mid = (ht - RULER) / 2.0, amp = mid - 12;
	double pos = w.pos;
	GByteArray *p = shown_peaks();
	gboolean rec = w.mode == M_RECORD;
	if (p && p->len) {
		int per = (int)(BAR_SECS * PEAK_RATE);
		guint bars = (p->len + per - 1) / per;
		gint64 first = MAX(0, (gint64)floor((pos - cx / PX_PER_SEC) / BAR_SECS));
		for (guint i = (guint)first; i < bars; i++) {
			double x = cx + (i * BAR_SECS - pos) * PX_PER_SEC;
			if (x > wd)
				break;
			double v = level(p, i * per, per), h = MAX(1.5, v * amp * 2);
			if (rec || x <= cx)
				cairo_set_source_rgb(cr, rec ? RED[0] : .92, rec ? RED[1] : .92, rec ? RED[2] : .93);
			else
				cairo_set_source_rgb(cr, .5, .5, .53);
			cairo_rectangle(cr, x, mid - h / 2, 2, h);
			cairo_fill(cr);
		}
	}
	/* The seconds along the bottom. */
	PangoLayout *pl = gtk_widget_create_pango_layout(da, "");
	PangoFontDescription *fd = pango_font_description_from_string("Sans 7.5");
	pango_layout_set_font_description(pl, fd);
	pango_font_description_free(fd);
	double t0 = floor((pos - cx / PX_PER_SEC) * 4) / 4;
	for (double t = MAX(0, t0); ; t += .25) {
		double x = cx + (t - pos) * PX_PER_SEC;
		if (x > wd)
			break;
		gboolean whole = fabs(t - round(t)) < .01;
		cairo_set_source_rgb(cr, .4, .4, .43);
		cairo_rectangle(cr, floor(x), ht - RULER, 1, whole ? 7 : 4);
		cairo_fill(cr);
		if (whole) {
			char s[16];
			int si = (int)round(t);
			g_snprintf(s, sizeof s, "%02d:%02d", si / 60, si % 60);
			pango_layout_set_text(pl, s, -1);
			cairo_set_source_rgb(cr, .55, .55, .58);
			cairo_move_to(cr, x + 3, ht - RULER + 6);
			pango_cairo_show_layout(cr, pl);
		}
	}
	g_object_unref(pl);
	/* The playhead. */
	cairo_set_source_rgb(cr, RED[0], RED[1], RED[2]);
	cairo_rectangle(cr, cx - .75, 6, 1.5, ht - RULER - 6);
	cairo_fill(cr);
	cairo_arc(cr, cx, 6, 3, 0, 2 * G_PI);
	cairo_arc(cr, cx, ht - RULER, 3, 0, 2 * G_PI);
	cairo_fill(cr);
	return TRUE;
}

static gboolean draw_strip(GtkWidget *da, cairo_t *cr, gpointer u)
{
	(void)u;
	int wd = gtk_widget_get_allocated_width(da), ht = gtk_widget_get_allocated_height(da);
	rounded(cr, 0, 0, wd, ht, 6);
	cairo_set_source_rgb(cr, .14, .14, .15);
	cairo_fill(cr);
	GByteArray *p = shown_peaks();
	double dur = duration();
	/* Recording, it fills as it goes: at least half a minute across. */
	double span = w.mode == M_RECORD ? MAX(dur, 30) : dur;
	if (p && p->len && span > 0) {
		double per_px = span * PEAK_RATE / wd;
		double played = w.pos / span * wd;
		for (int x = 2; x < wd - 2; x += 3) {
			guint i = (guint)(x * per_px);
			if (i >= p->len)
				break;
			double v = level(p, i, MAX(1, (guint)(per_px * 3))), h = MAX(1, v * (ht - 10));
			gboolean rec = w.mode == M_RECORD;
			if (rec)
				cairo_set_source_rgb(cr, RED[0], RED[1], RED[2]);
			else if (x <= played)
				cairo_set_source_rgb(cr, .92, .92, .93);
			else
				cairo_set_source_rgb(cr, .5, .5, .53);
			cairo_rectangle(cr, x, ht / 2.0 - h / 2, 1.6, h);
			cairo_fill(cr);
		}
	}
	if (w.mode == M_TRIM && dur > 0) {
		double a = w.trim_a / dur * wd, b = w.trim_b / dur * wd;
		cairo_set_source_rgba(cr, 0, 0, 0, .55);
		cairo_rectangle(cr, 0, 0, a, ht);
		cairo_rectangle(cr, b, 0, wd - b, ht);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, .99, .76, .15);
		cairo_set_line_width(cr, 2.5);
		cairo_rectangle(cr, a + 1.25, 1.25, b - a - 2.5, ht - 2.5);
		cairo_stroke(cr);
		cairo_rectangle(cr, a, 0, 7, ht);
		cairo_rectangle(cr, b - 7, 0, 7, ht);
		cairo_fill(cr);
	}
	if (span > 0 && w.mode != M_RECORD) {
		double x = w.pos / span * wd;
		cairo_set_source_rgb(cr, RED[0], RED[1], RED[2]);
		rounded(cr, CLAMP(x - 2, 0, wd - 4), 0, 4, ht, 2);
		cairo_fill(cr);
	}
	return TRUE;
}

/* The buttons' pictures: play or pause, the 15-second skips, the record button. */
static gboolean draw_glyph(GtkWidget *da, cairo_t *cr, gpointer u)
{
	int kind = GPOINTER_TO_INT(u);
	int wd = gtk_widget_get_allocated_width(da), ht = gtk_widget_get_allocated_height(da);
	double cx = wd / 2.0, cy = ht / 2.0;
	GdkRGBA fg;
	GtkStyleContext *sc = gtk_widget_get_style_context(da);
	gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
	gdk_cairo_set_source_rgba(cr, &fg);
	switch (kind) {
	case 0:         /* play, or pause while playing */
		if (w.player && player_playing(w.player)) {
			cairo_rectangle(cr, cx - 7, cy - 9, 5, 18);
			cairo_rectangle(cr, cx + 2, cy - 9, 5, 18);
		} else {
			cairo_move_to(cr, cx - 6, cy - 10);
			cairo_line_to(cr, cx + 10, cy);
			cairo_line_to(cr, cx - 6, cy + 10);
			cairo_close_path(cr);
		}
		cairo_fill(cr);
		break;
	case 1:         /* back 15 */
	case 2: {       /* ahead 15 */
		double s = kind == 1 ? -1 : 1, r = 10;
		cairo_set_line_width(cr, 1.5);
		if (kind == 1)
			cairo_arc(cr, cx, cy, r, -G_PI / 2 + .55, -G_PI / 2 + 2 * G_PI - .25);
		else
			cairo_arc_negative(cr, cx, cy, r, -G_PI / 2 - .55, -G_PI / 2 - 2 * G_PI + .25);
		cairo_stroke(cr);
		double ax = cx + s * 2.5, ay = cy - r;
		cairo_move_to(cr, ax + s * 4, ay);
		cairo_line_to(cr, ax - s * 1, ay - 3.5);
		cairo_line_to(cr, ax - s * 1, ay + 3.5);
		cairo_close_path(cr);
		cairo_fill(cr);
		PangoLayout *pl = gtk_widget_create_pango_layout(da, "15");
		PangoFontDescription *fd = pango_font_description_from_string("Sans Bold 7");
		pango_layout_set_font_description(pl, fd);
		pango_font_description_free(fd);
		int tw, th;
		pango_layout_get_pixel_size(pl, &tw, &th);
		cairo_move_to(cr, cx - tw / 2.0, cy - th / 2.0);
		pango_cairo_show_layout(cr, pl);
		g_object_unref(pl);
		break;
	}
	case 3: {       /* the record button: a ring, a red dot (a red square while recording) */
		double r = MIN(wd, ht) / 2.0 - 2;
		cairo_set_line_width(cr, 3);
		cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, .3);
		cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_set_source_rgb(cr, RED[0], RED[1], RED[2]);
		if (w.mode == M_RECORD) {
			rounded(cr, cx - r * .42, cy - r * .42, r * .84, r * .84, 3);
		} else {
			cairo_arc(cr, cx, cy, r - 5, 0, 2 * G_PI);
		}
		cairo_fill(cr);
		break;
	}
	case 4:         /* pause while recording, or a red dot to carry on */
		cairo_set_source_rgb(cr, RED[0], RED[1], RED[2]);
		if (w.rec && recorder_paused(w.rec))
			cairo_arc(cr, cx, cy, 7, 0, 2 * G_PI);
		else {
			cairo_rectangle(cr, cx - 6, cy - 8, 4.5, 16);
			cairo_rectangle(cr, cx + 1.5, cy - 8, 4.5, 16);
		}
		cairo_fill(cr);
		break;
	}
	return TRUE;
}

static GtkWidget *glyph_button(int kind, int size, const char *tip, GCallback cb)
{
	GtkWidget *b = gtk_button_new();
	GtkWidget *da = gtk_drawing_area_new();
	gtk_widget_set_size_request(da, size, size);
	g_signal_connect(da, "draw", G_CALLBACK(draw_glyph), GINT_TO_POINTER(kind));
	gtk_container_add(GTK_CONTAINER(b), da);
	gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	if (cb)
		g_signal_connect_swapped(b, "clicked", cb, NULL);
	return b;
}

static void redraw(void)
{
	gtk_widget_queue_draw(w.wave);
	gtk_widget_queue_draw(w.strip);
	gtk_widget_queue_draw(w.b_play);
	gtk_widget_queue_draw(w.b_pause);
	gtk_widget_queue_draw(w.record);
}

/* ---- Reading waveforms in the background, one at a time ---- */

static Memo *memo_at_path(const char *path)
{
	for (guint i = 0; w.memos && i < w.memos->len; i++)
		if (!g_strcmp0(((Memo *)w.memos->pdata[i])->path, path))
			return w.memos->pdata[i];
	return NULL;
}

static void read_next(void);

static void on_read(gboolean ok, GByteArray *peaks, gint64 samples, gpointer data)
{
	char *path = data;
	Memo *m = memo_at_path(path);
	if (ok && m) {
		if (m->peaks)
			g_byte_array_unref(m->peaks);
		m->peaks = g_byte_array_ref(peaks);
		m->samples = samples;
		memo_remember(m);
		fill_list(w.cur ? w.cur->path : NULL);
		if (m == w.cur)
			redraw();
	}
	g_free(path);
	w.decoding = FALSE;
	read_next();
}

static void read_next(void)
{
	if (w.decoding || w.trimming || w.mode == M_RECORD)
		return;
	char *path = g_queue_pop_head(&w.reading);
	if (!path)
		return;
	w.decoding = TRUE;
	decode_file(path, 0, -1, NULL, on_read, path);
}

static void want_waveform(Memo *m, gboolean first)
{
	if (m->peaks || memo_load_peaks(m)) {
		if (m->samples)
			return;
		m->samples = (gint64)m->peaks->len * PEAK_SAMPLES;
		return;
	}
	for (GList *l = w.reading.head; l; l = l->next)
		if (!g_strcmp0(l->data, m->path))
			return;
	if (first)
		g_queue_push_head(&w.reading, g_strdup(m->path));
	else
		g_queue_push_tail(&w.reading, g_strdup(m->path));
	read_next();
}

/* ---- The list ---- */

static void row_fill(GtkWidget *row, Memo *m)
{
	GtkWidget *old = gtk_bin_get_child(GTK_BIN(row));
	if (old)
		gtk_widget_destroy(old);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	GtkWidget *name = gtk_label_new(m->name);
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
	add_class(name, "memo-name");
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	g_autofree char *when = date_text(m->recorded, FALSE);
	GtkWidget *d = gtk_label_new(when);
	add_class(d, "memo-meta");
	g_autofree char *len = m->samples ? length_text(secs_of(m->samples)) : g_strdup("");
	GtkWidget *l = gtk_label_new(len);
	add_class(l, "memo-meta");
	gtk_box_pack_start(GTK_BOX(h), d, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(h), l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), name, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), h, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(row), v);
	gtk_widget_show_all(v);
}

static gboolean list_filter(GtkListBoxRow *row, gpointer u)
{
	(void)u;
	const char *q = gtk_entry_get_text(GTK_ENTRY(w.search));
	if (!*q)
		return TRUE;
	Memo *m = g_object_get_data(G_OBJECT(row), "memo");
	g_autofree char *a = g_utf8_casefold(m->name, -1), *b = g_utf8_casefold(q, -1);
	return strstr(a, b) != NULL;
}

static void fill_list(const char *select)
{
	w.filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w.list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	GtkWidget *pick = NULL;
	for (guint i = 0; i < w.memos->len; i++) {
		Memo *m = w.memos->pdata[i];
		GtkWidget *row = gtk_list_box_row_new();
		g_object_set_data(G_OBJECT(row), "memo", m);
		row_fill(row, m);
		gtk_widget_show(row);
		gtk_list_box_insert(GTK_LIST_BOX(w.list), row, -1);
		if (select && !g_strcmp0(select, m->path))
			pick = row;
	}
	if (pick)
		gtk_list_box_select_row(GTK_LIST_BOX(w.list), GTK_LIST_BOX_ROW(pick));
	gtk_stack_set_visible_child_name(GTK_STACK(w.list_stack), w.memos->len ? "list" : "empty");
	w.filling = FALSE;
}

/* Read the folder again, keeping the waveforms already read. */
static void rescan(const char *select)
{
	GPtrArray *old = w.memos;
	w.memos = memos_scan();
	for (guint i = 0; old && i < old->len; i++) {
		Memo *o = old->pdata[i];
		Memo *n = memo_at_path(o->path);
		if (n && o->peaks && !n->peaks)
			n->peaks = g_byte_array_ref(o->peaks);
		if (n && !n->samples)
			n->samples = o->samples;
	}
	g_autofree char *cur = select ? g_strdup(select) : w.cur ? g_strdup(w.cur->path) : NULL;
	w.cur = cur ? memo_at_path(cur) : NULL;
	fill_list(cur);
	if (old)
		g_ptr_array_free(old, TRUE);
	for (guint i = 0; i < w.memos->len; i++)
		want_waveform(w.memos->pdata[i], FALSE);
}

static void on_row(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb; (void)u;
	if (w.filling || w.mode == M_RECORD || !row)
		return;
	show_memo(g_object_get_data(G_OBJECT(row), "memo"));
}

/* ---- Playing ---- */

static gboolean on_tick(gpointer u)
{
	(void)u;
	if (w.mode == M_RECORD && w.rec) {
		GByteArray *p = recorder_peaks(w.rec);
		if (w.rec_peaks)
			g_byte_array_unref(w.rec_peaks);
		w.rec_peaks = p;
		w.pos = secs_of(recorder_samples(w.rec));
		set_time_label(w.pos);
		redraw();
		return G_SOURCE_CONTINUE;
	}
	if (w.player && player_playing(w.player)) {
		double p = player_position(w.player);
		if (p >= 0)
			w.pos = p;
		/* Trimming, it plays only the part kept. */
		if (w.mode == M_TRIM && w.pos >= w.trim_b) {
			player_pause(w.player);
			w.pos = w.trim_b;
		}
		set_time_label(w.pos);
		redraw();
		return G_SOURCE_CONTINUE;
	}
	w.tick = 0;
	redraw();
	return G_SOURCE_REMOVE;
}

static void ticking(void)
{
	if (!w.tick)
		w.tick = g_timeout_add(50, on_tick, NULL);
}

static void on_ended(gpointer u)
{
	(void)u;
	w.pos = w.mode == M_TRIM ? w.trim_a : 0;
	if (w.player)
		player_seek(w.player, w.pos);
	set_time_label(w.pos);
	redraw();
}

static void seek_to(double s)
{
	double dur = duration();
	w.pos = CLAMP(s, 0, dur);
	if (w.player && w.cur)
		player_seek(w.player, w.pos);
	set_time_label(w.pos);
	redraw();
}

static void cmd_play(void)
{
	if (!w.cur || w.mode == M_RECORD || !w.player)
		return;
	if (player_playing(w.player)) {
		player_pause(w.player);
	} else {
		double dur = duration();
		if (w.mode == M_TRIM && (w.pos < w.trim_a || w.pos >= w.trim_b - .05))
			seek_to(w.trim_a);
		else if (w.pos >= dur - .05)
			seek_to(0);
		player_play(w.player);
		ticking();
	}
	redraw();
}

static void cmd_back(void) { if (w.cur && w.mode != M_RECORD) seek_to(w.pos - 15); }
static void cmd_ahead(void) { if (w.cur && w.mode != M_RECORD) seek_to(w.pos + 15); }

static void show_memo(Memo *m)
{
	if (w.player)
		player_close(w.player);
	w.cur = m;
	w.pos = 0;
	if (w.mode == M_TRIM)
		w.mode = M_IDLE;
	if (!m) {
		gtk_stack_set_visible_child_name(GTK_STACK(w.pane_stack), "empty");
		update_controls();
		return;
	}
	gtk_stack_set_visible_child_name(GTK_STACK(w.pane_stack), "memo");
	gtk_entry_set_text(GTK_ENTRY(w.title), m->name);
	g_autofree char *when = date_text(m->recorded, TRUE);
	gtk_label_set_text(GTK_LABEL(w.date), when);
	want_waveform(m, TRUE);
	if (w.player)
		player_open(w.player, m->path);
	set_time_label(0);
	update_controls();
	redraw();
}

/* ---- Recording ---- */

static void on_recorded(Recorder *r, gboolean ok, const char *error, gpointer u)
{
	(void)u;
	if (w.tick)
		g_source_remove(w.tick);
	w.tick = 0;
	g_autofree char *final = memos_path_for(w.rec_name);
	if (ok && g_rename(w.rec_part, final) == 0) {
		Memo m = {final, w.rec_name, w.rec_started, recorder_samples(r), recorder_peaks(r)};
		memo_remember(&m);
		g_byte_array_unref(m.peaks);
	} else {
		g_unlink(w.rec_part);
		if (!w.quit_after)
			tell("The recording couldn’t be made.", error ? error : "Is a microphone connected, and turned up?");
	}
	recorder_free(r);
	w.rec = NULL;
	w.mode = M_IDLE;
	gtk_widget_set_sensitive(w.title, TRUE);
	if (w.rec_peaks)
		g_byte_array_unref(w.rec_peaks);
	w.rec_peaks = NULL;
	g_clear_pointer(&w.rec_part, g_free);
	g_clear_pointer(&w.rec_name, g_free);
	if (w.quit_after) {
		gtk_widget_destroy(GTK_WIDGET(w.win));
		return;
	}
	rescan(final);
	show_memo(memo_at_path(final));
	read_next();
}

static void cmd_record(void)
{
	if (w.mode == M_RECORD) {
		/* The record button again (or Done): the recording is written. */
		gtk_widget_set_sensitive(w.b_done, FALSE);
		gtk_widget_set_sensitive(w.b_pause, FALSE);
		recorder_finish(w.rec);
		return;
	}
	if (w.trimming)
		return;
	if (w.player)
		player_close(w.player);
	w.mode = M_IDLE;
	w.rec_name = memos_new_name();
	g_autofree char *final = memos_path_for(w.rec_name);
	g_autofree char *dir = g_path_get_dirname(final), *base = g_path_get_basename(final);
	g_autofree char *part = g_strdup_printf(".%s.part", base);
	w.rec_part = g_build_filename(dir, part, NULL);
	GError *e = NULL;
	w.rec = recorder_start(w.rec_part, on_recorded, NULL, &e);
	if (!w.rec) {
		tell("Voice Memos can’t hear the microphone.", e ? e->message : NULL);
		g_clear_error(&e);
		g_clear_pointer(&w.rec_name, g_free);
		g_clear_pointer(&w.rec_part, g_free);
		return;
	}
	w.rec_started = g_get_real_time() / G_USEC_PER_SEC;
	w.mode = M_RECORD;
	w.pos = 0;
	gtk_list_box_unselect_all(GTK_LIST_BOX(w.list));
	gtk_stack_set_visible_child_name(GTK_STACK(w.pane_stack), "memo");
	gtk_entry_set_text(GTK_ENTRY(w.title), w.rec_name);
	gtk_widget_set_sensitive(w.title, FALSE);
	gtk_label_set_text(GTK_LABEL(w.date), "Recording…");
	gtk_widget_set_sensitive(w.b_done, TRUE);
	gtk_widget_set_sensitive(w.b_pause, TRUE);
	set_time_label(0);
	update_controls();
	ticking();
}

static void cmd_pause_recording(void)
{
	if (w.mode != M_RECORD || !w.rec)
		return;
	recorder_pause(w.rec, !recorder_paused(w.rec));
	gtk_label_set_text(GTK_LABEL(w.date), recorder_paused(w.rec) ? "Paused" : "Recording…");
	redraw();
}

/* ---- Trim, rename, delete ---- */

static void cmd_trim(void)
{
	if (!w.cur || w.mode == M_RECORD || w.trimming || duration() <= 0)
		return;
	if (w.player)
		player_pause(w.player);
	w.mode = M_TRIM;
	w.trim_a = 0;
	w.trim_b = duration();
	update_controls();
	redraw();
}

static void cmd_trim_cancel(void)
{
	if (w.mode != M_TRIM)
		return;
	w.mode = M_IDLE;
	update_controls();
	redraw();
}

static void on_trimmed(gboolean ok, GByteArray *peaks, gint64 samples, gpointer data)
{
	char *path = data;
	w.trimming = FALSE;
	w.mode = M_IDLE;
	Memo *m = memo_at_path(path);
	if (ok && m) {
		if (m->peaks)
			g_byte_array_unref(m->peaks);
		m->peaks = g_byte_array_ref(peaks);
		m->samples = samples;
		memo_remember(m);
		fill_list(path);
		if (m == w.cur)
			show_memo(m);
	} else {
		tell("The recording couldn’t be trimmed.", NULL);
		update_controls();
	}
	g_free(path);
	read_next();
}

static void trim_to(double a, double b)
{
	if (!w.cur || w.trimming)
		return;
	if (w.player)
		player_close(w.player);
	w.trimming = TRUE;
	gtk_label_set_text(GTK_LABEL(w.time), "Trimming…");
	update_controls();
	decode_file(w.cur->path, (gint64)(a * RATE), (gint64)(b * RATE), w.cur->path, on_trimmed, g_strdup(w.cur->path));
}

static void cmd_trim_apply(void)
{
	if (w.mode != M_TRIM)
		return;
	if (w.trim_a <= 0.01 && w.trim_b >= duration() - .01) {
		cmd_trim_cancel();
		return;
	}
	trim_to(w.trim_a, w.trim_b);
}

static void commit_name(void)
{
	if (!w.cur || w.mode == M_RECORD)
		return;
	g_autofree char *name = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(w.title))));
	if (!g_strcmp0(name, w.cur->name))
		return;
	GError *e = NULL;
	if (!memo_rename(w.cur, name, &e)) {
		gtk_entry_set_text(GTK_ENTRY(w.title), w.cur->name);
		tell("The recording couldn’t be renamed.", e ? e->message : NULL);
		g_clear_error(&e);
		return;
	}
	if (w.player)
		player_open(w.player, w.cur->path);
	GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(w.list));
	if (row)
		row_fill(GTK_WIDGET(row), w.cur);
}

static void on_title_activate(GtkEntry *e, gpointer u)
{
	(void)e; (void)u;
	commit_name();
	gtk_widget_grab_focus(w.list);
}

static gboolean on_title_focus_out(GtkWidget *e, GdkEvent *ev, gpointer u)
{
	(void)e; (void)ev; (void)u;
	commit_name();
	return FALSE;
}

static void cmd_rename(void)
{
	if (w.cur && w.mode != M_RECORD) {
		gtk_widget_grab_focus(w.title);
		gtk_editable_select_region(GTK_EDITABLE(w.title), 0, -1);
	}
}

static void cmd_delete(void)
{
	if (!w.cur || w.mode == M_RECORD || w.trimming)
		return;
	if (w.player)
		player_close(w.player);
	GError *e = NULL;
	guint i = 0;
	g_ptr_array_find(w.memos, w.cur, &i);
	if (!memo_delete(w.cur, &e)) {
		tell("The recording couldn’t be deleted.", e ? e->message : NULL);
		g_clear_error(&e);
		return;
	}
	Memo *next = i + 1 < w.memos->len ? w.memos->pdata[i + 1] : i > 0 ? w.memos->pdata[i - 1] : NULL;
	g_autofree char *keep = next ? g_strdup(next->path) : NULL;
	w.cur = NULL;
	rescan(keep);
	show_memo(keep ? memo_at_path(keep) : NULL);
}

static void cmd_show_in_files(void)
{
	g_autofree char *uri = g_filename_to_uri(memos_dir(), NULL, NULL);
	gtk_show_uri_on_window(w.win, uri, GDK_CURRENT_TIME, NULL);
}

/* ---- The waveforms' clicks and drags ---- */

static gboolean on_wave_press(GtkWidget *da, GdkEventButton *e, gpointer u)
{
	(void)da; (void)u;
	if (e->button != 1 || !w.cur || w.mode == M_RECORD || w.trimming)
		return FALSE;
	w.drag = 1;
	w.drag_x = e->x;
	w.drag_pos = w.pos;
	return TRUE;
}

static gboolean on_strip_press(GtkWidget *da, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->button != 1 || !w.cur || w.mode == M_RECORD || w.trimming)
		return FALSE;
	double wd = gtk_widget_get_allocated_width(da), dur = duration();
	if (dur <= 0)
		return TRUE;
	if (w.mode == M_TRIM) {
		double a = w.trim_a / dur * wd, b = w.trim_b / dur * wd;
		if (fabs(e->x - a) < 10) {
			w.drag = 3;
			return TRUE;
		}
		if (fabs(e->x - b) < 10) {
			w.drag = 4;
			return TRUE;
		}
	}
	w.drag = 2;
	seek_to(e->x / wd * dur);
	return TRUE;
}

static gboolean on_motion(GtkWidget *da, GdkEventMotion *e, gpointer u)
{
	(void)u;
	double wd = gtk_widget_get_allocated_width(da), dur = duration();
	if (!w.drag || dur <= 0)
		return FALSE;
	if (w.drag == 1 && da == w.wave)
		seek_to(w.drag_pos - (e->x - w.drag_x) / PX_PER_SEC);
	else if (w.drag == 2 && da == w.strip)
		seek_to(e->x / wd * dur);
	else if (w.drag == 3 && da == w.strip) {
		w.trim_a = CLAMP(e->x / wd * dur, 0, w.trim_b - .5);
		seek_to(w.trim_a);
	} else if (w.drag == 4 && da == w.strip) {
		w.trim_b = CLAMP(e->x / wd * dur, w.trim_a + .5, dur);
		seek_to(w.trim_b);
	}
	return TRUE;
}

static gboolean on_release(GtkWidget *da, GdkEventButton *e, gpointer u)
{
	(void)da; (void)e; (void)u;
	w.drag = 0;
	return FALSE;
}

/* ---- The buttons along the bottom, for each mode ---- */

static void update_controls(void)
{
	gboolean rec = w.mode == M_RECORD, trim = w.mode == M_TRIM, have = w.cur != NULL;
	gtk_widget_set_visible(w.b_back, !rec && !trim);
	gtk_widget_set_visible(w.b_fwd, !rec && !trim);
	gtk_widget_set_visible(w.b_play, !rec);
	gtk_widget_set_visible(w.b_pause, rec);
	gtk_widget_set_visible(w.b_done, rec);
	gtk_widget_set_visible(w.b_cancel, trim);
	gtk_widget_set_visible(w.b_apply, trim);
	gtk_widget_set_sensitive(w.b_trim, have && !rec && !trim && !w.trimming);
	gtk_widget_set_sensitive(w.b_delete, have && !rec && !w.trimming);
	gtk_widget_set_sensitive(w.b_play, have && !w.trimming);
	gtk_widget_set_visible(w.b_trim, !rec);
	gtk_widget_set_visible(w.b_delete, !rec);
	gtk_widget_set_sensitive(w.list, !rec);
	redraw();
}

/* ---- Menus and keys ---- */

static void cmd_close(void) { gtk_window_close(w.win); }

/* The menu bar's menus (g4menu.h): each item an action of Voice Memos' */
#define ACTION(name, cmd) \
	static void act_##name(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; cmd(); }
ACTION(record, cmd_record)
ACTION(rename, cmd_rename)
ACTION(show_in_files, cmd_show_in_files)
ACTION(delete, cmd_delete)
ACTION(close, cmd_close)
ACTION(trim, cmd_trim)
ACTION(play, cmd_play)
ACTION(back, cmd_back)
ACTION(ahead, cmd_ahead)

static const GActionEntry actions[] = {
	{"new-recording", act_record, NULL, NULL, NULL, {0}}, {"rename", act_rename, NULL, NULL, NULL, {0}},
	{"show-in-files", act_show_in_files, NULL, NULL, NULL, {0}}, {"delete", act_delete, NULL, NULL, NULL, {0}},
	{"close", act_close, NULL, NULL, NULL, {0}}, {"quit", act_close, NULL, NULL, NULL, {0}},
	{"trim", act_trim, NULL, NULL, NULL, {0}},
	{"play-pause", act_play, NULL, NULL, NULL, {0}}, {"back", act_back, NULL, NULL, NULL, {0}},
	{"ahead", act_ahead, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Voice Memos", NULL, NULL},
	{"Hide Voice Memos", "app.hide", "<Primary>h"}, {"-", NULL, NULL},
	{"Quit Voice Memos", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Recording", "app.new-recording", "<Primary>n"}, {"Rename", "app.rename", "<Primary>r"},
	{"Show in Files", "app.show-in-files", NULL}, {"-", NULL, NULL},
	{"Delete", "app.delete", "<Primary>BackSpace"}, {"-", NULL, NULL}, {"Close", "app.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL},
	{"Trim Recording", "app.trim", "<Primary>t"},
	{"Controls", NULL, NULL},
	{"Play or Pause", "app.play-pause", "space"}, {"Back 15 Seconds", "app.back", "<Primary>Left"},
	{"Ahead 15 Seconds", "app.ahead", "<Primary>Right"},
};

static void menus_install(void)
{
	g_action_map_add_action_entries(G_ACTION_MAP(w.app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(w.app, menu, G_N_ELEMENTS(menu));
}

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, gpointer u)
{
	(void)wd; (void)u;
	GdkModifierType m = e->state;
	gboolean cmd = (m & (GDK_SUPER_MASK | GDK_MOD4_MASK)) != 0, ctrl = (m & GDK_CONTROL_MASK) != 0;
	GtkWidget *f = gtk_window_get_focus(w.win);
	gboolean in_entry = f && GTK_IS_ENTRY(f);
	if (!(cmd || ctrl)) {
		if (in_entry) {
			if (e->keyval == GDK_KEY_Escape && f == w.title) {
				gtk_entry_set_text(GTK_ENTRY(w.title), w.cur ? w.cur->name : "");
				gtk_widget_grab_focus(w.list);
				return TRUE;
			}
			return FALSE;
		}
		switch (e->keyval) {
		case GDK_KEY_space: w.mode == M_RECORD ? cmd_pause_recording() : cmd_play(); return TRUE;
		case GDK_KEY_Delete: case GDK_KEY_BackSpace: cmd_delete(); return TRUE;
		case GDK_KEY_Return: case GDK_KEY_KP_Enter:
			if (w.mode == M_TRIM) cmd_trim_apply(); else if (w.mode == M_RECORD) cmd_record(); else return FALSE;
			return TRUE;
		case GDK_KEY_Escape: if (w.mode == M_TRIM) { cmd_trim_cancel(); return TRUE; } return FALSE;
		default: return FALSE;
		}
	}
	switch (gdk_keyval_to_lower(e->keyval)) {
	case GDK_KEY_n: cmd_record(); break;
	case GDK_KEY_r: cmd_rename(); break;
	case GDK_KEY_t: cmd_trim(); break;
	case GDK_KEY_w: case GDK_KEY_q: cmd_close(); break;
	case GDK_KEY_BackSpace: if (in_entry) return FALSE; cmd_delete(); break;
	case GDK_KEY_Left: cmd_back(); break;
	case GDK_KEY_Right: cmd_ahead(); break;
	default: return FALSE;
	}
	return TRUE;
}

static gboolean on_delete_event(GtkWidget *wd, GdkEvent *e, gpointer u)
{
	(void)wd; (void)e; (void)u;
	if (w.mode == M_RECORD && w.rec) {
		/* A recording under way is kept: written, then the window closes. */
		w.quit_after = TRUE;
		recorder_finish(w.rec);
		return TRUE;
	}
	commit_name();
	return FALSE;
}

/* ---- Building it ---- */

static const char css[] =
	/* (the sidebar, its selection and search field are the theme's: base.css, "Modern"; nothing here colours what
	 * it does, as this comes after it whatever the selector) */
	".vm-window .vm-side list row { padding: 8px 14px 8px 18px; border-bottom: 1px solid alpha(@g4_separator, .8); }\n"
	".vm-window .vm-heading { font-weight: bold; font-size: 16px; padding: 0 18px 6px; }\n"
	".vm-window .vm-side entry { margin: 0 14px 8px; }\n"
	".vm-window .memo-name { font-weight: bold; }\n"
	".vm-window .memo-meta { opacity: .6; font-size: 92%; }\n"
	".vm-window .vm-record-bar { border-top: 1px solid @g4_separator; padding: 10px; }\n"
	".vm-window .vm-record { padding: 0; border-radius: 50%; }\n"
	".vm-window .vm-pane { background-color: @g4_window; padding: 8px 18px 12px; }\n"
	".vm-window entry.vm-title { font-size: 160%; font-weight: bold; border: none; background: transparent;"
	"  box-shadow: none; padding: 0; }\n"
	".vm-window entry.vm-title:focus { background-color: @g4_content; box-shadow: 0 0 0 2px @g4_focus_ring; }\n"
	".vm-window .vm-date { opacity: .55; }\n"
	".vm-window .vm-time { font-size: 260%; font-weight: 600; font-feature-settings: \"tnum\"; }\n"
	".vm-window .vm-controls button { padding: 4px 10px; }\n"
	".vm-window .vm-pause { border-radius: 18px; padding: 4px 22px; }\n"
	".vm-window .vm-empty { opacity: .45; font-size: 115%; }\n"
	".vm-window menubar { padding: 0; box-shadow: none; border-bottom: 1px solid @g4_separator; }\n"
	".vm-window menubar > menuitem { padding: 2px 9px; }\n";

#define TOP_ROW 40                  /* the lights' row, at the sidebar's top and beside the title */

static void build(void)
{
	GtkWidget *win = gtk_application_window_new(w.app);
	w.win = GTK_WINDOW(win);
	gtk_window_set_title(w.win, "Voice Memos");
	gtk_window_set_default_size(w.win, 820, 520);
	add_class(win, "vm-window");
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

	/* The recordings, and the record button. */
	GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(side, "vm-side");
	add_class(side, "g4-sidebar");
	gtk_widget_set_size_request(side, 250, -1);
	/* (room for the lights: no title bar, they sit at the sidebar's top; g4frame.h) */
	gtk_box_pack_start(GTK_BOX(side), g4_frame_lights_space(TOP_ROW), FALSE, FALSE, 0);
	GtkWidget *head = gtk_label_new("All Recordings");
	gtk_label_set_xalign(GTK_LABEL(head), 0);
	add_class(head, "vm-heading");
	gtk_box_pack_start(GTK_BOX(side), head, FALSE, FALSE, 0);
	w.search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(w.search), "Search");
	gtk_box_pack_start(GTK_BOX(side), w.search, FALSE, FALSE, 0);
	w.list = gtk_list_box_new();
	gtk_list_box_set_filter_func(GTK_LIST_BOX(w.list), list_filter, NULL, NULL);
	g_signal_connect(w.list, "row-selected", G_CALLBACK(on_row), NULL);
	g_signal_connect_swapped(w.search, "search-changed", G_CALLBACK(gtk_list_box_invalidate_filter), w.list);
	GtkWidget *lsw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(lsw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(lsw), w.list);
	GtkWidget *none = gtk_label_new("No Recordings");
	add_class(none, "vm-empty");
	w.list_stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(w.list_stack), lsw, "list");
	gtk_stack_add_named(GTK_STACK(w.list_stack), none, "empty");
	gtk_box_pack_start(GTK_BOX(side), w.list_stack, TRUE, TRUE, 0);
	GtkWidget *rbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(rbar, "vm-record-bar");
	w.record = glyph_button(3, 46, "Record (Ctrl+N)", G_CALLBACK(cmd_record));
	add_class(w.record, "vm-record");
	gtk_widget_set_halign(w.record, GTK_ALIGN_CENTER);
	gtk_box_set_center_widget(GTK_BOX(rbar), w.record);
	gtk_box_pack_end(GTK_BOX(side), rbar, FALSE, FALSE, 0);

	/* The recording chosen. */
	GtkWidget *pane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	add_class(pane, "vm-pane");
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	w.title = gtk_entry_new();
	add_class(w.title, "vm-title");
	gtk_entry_set_has_frame(GTK_ENTRY(w.title), FALSE);
	g_signal_connect(w.title, "activate", G_CALLBACK(on_title_activate), NULL);
	g_signal_connect(w.title, "focus-out-event", G_CALLBACK(on_title_focus_out), NULL);
	w.b_trim = gtk_button_new_from_icon_name("edit-cut-symbolic", GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_tooltip_text(w.b_trim, "Trim the recording (Ctrl+T)");
	g_signal_connect_swapped(w.b_trim, "clicked", G_CALLBACK(cmd_trim), NULL);
	w.b_delete = gtk_button_new_from_icon_name("user-trash-symbolic", GTK_ICON_SIZE_BUTTON);
	gtk_widget_set_tooltip_text(w.b_delete, "Move the recording to the Trash");
	g_signal_connect_swapped(w.b_delete, "clicked", G_CALLBACK(cmd_delete), NULL);
	for (GtkWidget **b = (GtkWidget *[]){w.b_trim, w.b_delete, NULL}; *b; b++) {
		gtk_widget_set_focus_on_click(*b, FALSE);
		gtk_widget_set_valign(*b, GTK_ALIGN_CENTER);
	}
	gtk_box_pack_start(GTK_BOX(top), w.title, TRUE, TRUE, 0);
	gtk_box_pack_end(GTK_BOX(top), w.b_delete, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(top), w.b_trim, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pane), top, FALSE, FALSE, 0);
	w.date = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(w.date), 0);
	add_class(w.date, "vm-date");
	gtk_box_pack_start(GTK_BOX(pane), w.date, FALSE, FALSE, 0);

	w.wave = gtk_drawing_area_new();
	gtk_widget_set_size_request(w.wave, -1, 170);
	gtk_widget_set_vexpand(w.wave, TRUE);
	w.strip = gtk_drawing_area_new();
	gtk_widget_set_size_request(w.strip, -1, 46);
	for (GtkWidget **d = (GtkWidget *[]){w.wave, w.strip, NULL}; *d; d++) {
		gtk_widget_add_events(*d, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK);
		g_signal_connect(*d, "motion-notify-event", G_CALLBACK(on_motion), NULL);
		g_signal_connect(*d, "button-release-event", G_CALLBACK(on_release), NULL);
	}
	g_signal_connect(w.wave, "draw", G_CALLBACK(draw_wave), NULL);
	g_signal_connect(w.strip, "draw", G_CALLBACK(draw_strip), NULL);
	g_signal_connect(w.wave, "button-press-event", G_CALLBACK(on_wave_press), NULL);
	g_signal_connect(w.strip, "button-press-event", G_CALLBACK(on_strip_press), NULL);
	gtk_widget_set_margin_top(w.wave, 6);
	gtk_box_pack_start(GTK_BOX(pane), w.wave, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(pane), w.strip, FALSE, FALSE, 4);
	w.time = gtk_label_new("00:00.00");
	add_class(w.time, "vm-time");
	gtk_box_pack_start(GTK_BOX(pane), w.time, FALSE, FALSE, 0);

	w.controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	add_class(w.controls, "vm-controls");
	gtk_widget_set_halign(w.controls, GTK_ALIGN_CENTER);
	w.b_back = glyph_button(1, 26, "Back 15 seconds", G_CALLBACK(cmd_back));
	w.b_play = glyph_button(0, 26, "Play or pause (Space)", G_CALLBACK(cmd_play));
	w.b_fwd = glyph_button(2, 26, "Ahead 15 seconds", G_CALLBACK(cmd_ahead));
	w.b_pause = glyph_button(4, 22, "Pause or carry on (Space)", G_CALLBACK(cmd_pause_recording));
	gtk_button_set_relief(GTK_BUTTON(w.b_pause), GTK_RELIEF_NORMAL);
	add_class(w.b_pause, "vm-pause");
	w.b_done = gtk_button_new_with_label("Done");
	add_class(w.b_done, "suggested-action");
	g_signal_connect_swapped(w.b_done, "clicked", G_CALLBACK(cmd_record), NULL);
	w.b_cancel = gtk_button_new_with_label("Cancel");
	g_signal_connect_swapped(w.b_cancel, "clicked", G_CALLBACK(cmd_trim_cancel), NULL);
	w.b_apply = gtk_button_new_with_label("Trim");
	add_class(w.b_apply, "suggested-action");
	g_signal_connect_swapped(w.b_apply, "clicked", G_CALLBACK(cmd_trim_apply), NULL);
	for (GtkWidget **b = (GtkWidget *[]){w.b_back, w.b_play, w.b_fwd, w.b_pause, w.b_done, w.b_cancel, w.b_apply, NULL};
	     *b; b++) {
		gtk_widget_show_all(*b);
		gtk_widget_set_no_show_all(*b, TRUE);
		gtk_box_pack_start(GTK_BOX(w.controls), *b, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(pane), w.controls, FALSE, FALSE, 0);

	GtkWidget *empty = gtk_label_new("Press the red button to record.");
	add_class(empty, "vm-empty");
	GtkWidget *empty_box = gtk_event_box_new();
	add_class(empty_box, "vm-pane");
	gtk_container_add(GTK_CONTAINER(empty_box), empty);
	w.pane_stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(w.pane_stack), pane, "memo");
	gtk_stack_add_named(GTK_STACK(w.pane_stack), empty_box, "empty");

	GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_paned_pack1(GTK_PANED(paned), side, FALSE, FALSE);
	gtk_paned_pack2(GTK_PANED(paned), w.pane_stack, TRUE, FALSE);
	gtk_box_pack_start(GTK_BOX(box), paned, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(win), box);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete_event), NULL);
	/* Frosted glass behind the sidebar (g4glass.h); no title bar (g4frame.h) */
	g4_glass_attach(w.win, side);
	g4_frame_integrate(w.win, side, TOP_ROW);
	gtk_widget_show_all(box);
}

/* ---- Tests: G4_VOICEMEMOS_TEST="step,step,..." a step every 0.5 s ---- */

static char **test_steps;
static int test_at;

static gboolean test_step(gpointer u)
{
	(void)u;
	const char *s = test_steps[test_at];
	if (!s) {
		g_strfreev(test_steps);
		return G_SOURCE_REMOVE;
	}
	test_at++;
	g_printerr("test: %s\n", s);
	if (!strcmp(s, "record") || !strcmp(s, "done")) cmd_record();
	else if (!strcmp(s, "pause")) cmd_pause_recording();
	else if (!strcmp(s, "play")) cmd_play();
	else if (!strcmp(s, "trim")) cmd_trim();
	else if (!strcmp(s, "apply")) cmd_trim_apply();
	else if (!strcmp(s, "delete")) cmd_delete();
	else if (!strcmp(s, "quit")) cmd_close();
	else if (g_str_has_prefix(s, "seek=")) seek_to(g_ascii_strtod(s + 5, NULL));
	else if (g_str_has_prefix(s, "pick=")) {
		GtkListBoxRow *r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(w.list), atoi(s + 5));
		if (r)
			gtk_list_box_select_row(GTK_LIST_BOX(w.list), r);
	} else if (g_str_has_prefix(s, "handles=")) {
		double a = 0, b = 0;
		sscanf(s + 8, "%lf:%lf", &a, &b);
		w.trim_a = a;
		w.trim_b = b;
		seek_to(a);
	} else if (g_str_has_prefix(s, "rename=")) {
		gtk_entry_set_text(GTK_ENTRY(w.title), s + 7);
		commit_name();
	}
	return G_SOURCE_CONTINUE;
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win,
 * and under any other theme no window of ours goes black for want of a name. */
static void g4_colour_fallback(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

static void on_startup(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	gdk_set_program_class("Voice Memos");
	gtk_window_set_default_icon_name("g4-voicememos");
	GError *e = NULL;
	if (!audio_init(&e)) {
		GtkWidget *m = gtk_message_dialog_new(NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
						      "Voice Memos can’t start its sound.");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", e ? e->message : "");
		gtk_dialog_run(GTK_DIALOG(m));
		gtk_widget_destroy(m);
		exit(1);
	}
	g4_colour_fallback();
	GtkCssProvider *p = gtk_css_provider_new();
	gtk_css_provider_load_from_data(p, css, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(p);
	g_queue_init(&w.reading);
	w.player = player_new(on_ended, NULL);
	menus_install();
	build();
	rescan(NULL);
	if (w.memos->len) {
		Memo *m = w.memos->pdata[0];
		fill_list(m->path);
		show_memo(m);
	} else {
		show_memo(NULL);
	}
	const char *test = g_getenv("G4_VOICEMEMOS_TEST");
	if (test && *test) {
		test_steps = g_strsplit(test, ",", -1);
		g_timeout_add(500, test_step, NULL);
	}
}

static void on_activate(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	static gboolean shown;
	gtk_window_present(w.win);
	/* Nothing chosen at first (not the search). */
	if (!shown)
		gtk_window_set_focus(w.win, NULL);
	shown = TRUE;
}

static gint on_local_options(GApplication *app, GVariantDict *opts, gpointer u)
{
	(void)app; (void)u;
	if (g_variant_dict_contains(opts, "version")) {
		g_print("Voice Memos %s (g4-voicememos), for G4 Linux\n", VM_VERSION);
		return 0;
	}
	return -1;
}

static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int vm_run(int argc, char **argv)
{
	g_set_prgname("g4-voicememos");
	g_set_application_name("Voice Memos");
	gdk_set_program_class("Voice Memos");
	gboolean unique = have_session_bus() && !g_getenv("G4_VOICEMEMOS_NO_UNIQUE");
	w.app = gtk_application_new(VM_APP_ID, unique ? G_APPLICATION_DEFAULT_FLAGS : G_APPLICATION_NON_UNIQUE);
	static const GOptionEntry options[] = {
		{"version", 'v', 0, G_OPTION_ARG_NONE, NULL, "Show Voice Memos' version", NULL},
		{NULL, 0, 0, 0, NULL, NULL, NULL},
	};
	g_application_add_main_option_entries(G_APPLICATION(w.app), options);
	g_application_set_option_context_summary(G_APPLICATION(w.app),
		"Voice Memos: record from the microphone; recordings go to ~/Music/Voice Memos.");
	g_signal_connect(w.app, "handle-local-options", G_CALLBACK(on_local_options), NULL);
	g_signal_connect(w.app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(w.app, "activate", G_CALLBACK(on_activate), NULL);
	int status = g_application_run(G_APPLICATION(w.app), argc, argv);
	g_object_unref(w.app);
	return status;
}
