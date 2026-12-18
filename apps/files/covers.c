/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Covers view: the folder's items as large covers in a row, the chosen one facing
 * you, the rest turned towards it in perspective with reflections on a black floor,
 * over the list.
 *
 * Drawn in software, not with OpenGL: the G4s' GPUs offer GL 1.x (GtkGLArea needs
 * 3.2), and a GL client is a risk on nouveau's NV3x driver. Each cover is drawn the
 * way Doom draws walls: a cover turned about its vertical axis is, on screen, a run
 * of vertical spans; for each screen column the texture column and the span's height
 * follow from one division (perspective-correct), and the span is a scaled copy of
 * one texture column. So the cost is one texel fetch (and a blend where the cover's
 * picture is see-through) per pixel covered: a few milliseconds a frame on a 1 GHz
 * G4. The frame is built in a shared-memory image the X server copies from.
 *
 * Textures are the covers' pictures fitted in a square of T pixels (T near the
 * centre cover's size), premultiplied ARGB: thumbnails of pictures and PDFs
 * (Entry.big), otherwise the file's icon drawn at T (one texture per icon).
 */
#include "files.h"
#include <math.h>
#include <string.h>
#include <time.h>

struct Tex {
	int T;
	guint32 *px;
};

typedef struct {
	int idx;
	double xl, xr, top, bot;
} Hit;

struct Covers {
	Win *w;
	GtkWidget *paned, *area, *list, *list_sw;
	GtkTreeModel *model;
	gulong sig[4];
	GPtrArray *rows;
	gboolean dirty;
	double pos, target;
	guint tick;
	gint64 last_us;
	cairo_surface_t *surf;
	int sw, sh;
	GHashTable *icon_tex;
	int T;
	Hit hits[64];
	int nhits;
	double bar_x, bar_w, bar_y, thumb_x, thumb_w;
	gboolean drag_bar;
	double drag_off;
	int frames;
	double draw_ms_sum;
	gint64 fps_since;
	int demo_frames;
	double demo_ms;
	guint demo_id;
	gint64 demo_end, demo_start;
	int demo_dir;
	gboolean syncing, placed;
	int floor_limit, bar_top, shown_w, last_ci;
	PangoLayout *name_layout, *kind_layout;
	Entry *shown;
	gint64 t_cpu, t_mark, last_draw, t_bg, t_covers, t_paint, t_flush, t_text;
};

#define THETA (70 * G_PI / 180)

static void tex_free(Tex *t)
{
	if (t) {
		g_free(t->px);
		g_free(t);
	}
}

void covers_entry_freed(Entry *e)
{
	if (e->tex) {
		tex_free(e->tex);
		e->tex = NULL;
	}
}

/* A picture fitted in T x T, standing on the bottom edge, premultiplied. */
static Tex *tex_from_pixbuf(GdkPixbuf *pb, int T)
{
	Tex *t = g_new0(Tex, 1);
	t->T = T;
	t->px = g_new0(guint32, T * T);
	int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
	GdkPixbuf *s = NULL;
	if (w > T || h > T || (w < T * 3 / 4 && h < T * 3 / 4 && w >= 48 && h >= 48)) {
		double k = (double)T / MAX(w, h);
		w = MAX(1, (int)(w * k + .5));
		h = MAX(1, (int)(h * k + .5));
		s = gdk_pixbuf_scale_simple(pb, w, h, GDK_INTERP_BILINEAR);
		pb = s;
	}
	int ox = (T - w) / 2, oy = T - h, nc = gdk_pixbuf_get_n_channels(pb), rs = gdk_pixbuf_get_rowstride(pb);
	gboolean alpha = gdk_pixbuf_get_has_alpha(pb);
	const guint8 *src = gdk_pixbuf_read_pixels(pb);
	/* Stored a column at a time: covers are drawn in vertical spans, so a span reads
	 * its texels one after another in memory. */
	for (int y = 0; y < h; y++) {
		const guint8 *p = src + y * rs;
		guint32 *d = t->px + ox * T + oy + y;
		for (int x = 0; x < w; x++, p += nc, d += T) {
			guint a = alpha ? p[3] : 255;
			guint r = p[0] * a / 255, g = p[1] * a / 255, b = p[2] * a / 255;
			*d = (a << 24) | (r << 16) | (g << 8) | b;
		}
	}
	if (s)
		g_object_unref(s);
	return t;
}

static Tex *tex_for(Covers *c, Entry *e)
{
	if (e->big) {
		if (e->tex && e->tex->T != c->T)
			covers_entry_freed(e);
		if (!e->tex)
			e->tex = tex_from_pixbuf(e->big, c->T);
		return e->tex;
	}
	Tex *t = g_hash_table_lookup(c->icon_tex, e->icon);
	if (!t) {
		t = tex_from_pixbuf(icon_pixbuf(e->icon, c->T), c->T);
		g_hash_table_insert(c->icon_tex, g_object_ref(e->icon), t);
	}
	return t;
}

/* ---- Rows ---- */

static void ensure_rows(Covers *c)
{
	if (!c->dirty && c->rows)
		return;
	if (!c->rows)
		c->rows = g_ptr_array_new();
	g_ptr_array_set_size(c->rows, 0);
	if (c->model) {
		GtkTreeIter it;
		gboolean ok = gtk_tree_model_get_iter_first(c->model, &it);
		while (ok) {
			Entry *e = row_entry(c->model, &it);
			if (e && !e->dummy)
				g_ptr_array_add(c->rows, e);
			ok = gtk_tree_model_iter_next(c->model, &it);
		}
	}
	c->dirty = FALSE;
	double max = MAX(0, (int)c->rows->len - 1);
	c->target = CLAMP(c->target, 0, max);
	c->pos = CLAMP(c->pos, 0, max);
}

/* ---- Drawing ---- */

static inline guint32 scale(guint32 s, guint m)
{
	return 0xff000000 | ((((s & 0xff00ff) * m) >> 8) & 0xff00ff) | ((((s & 0x00ff00) * m) >> 8) & 0x00ff00);
}

static inline guint32 blend(guint32 d, guint32 s, guint m, guint ma)
{
	guint a = ((s >> 24) * ma) >> 8;
	if (!a)
		return d;
	guint ia = 255 - a;
	guint32 rb = (((s & 0xff00ff) * m) >> 8) & 0xff00ff;
	guint32 g = (((s & 0x00ff00) * m) >> 8) & 0x00ff00;
	guint32 drb = (((d & 0xff00ff) * ia) >> 8) & 0xff00ff;
	guint32 dg = (((d & 0x00ff00) * ia) >> 8) & 0x00ff00;
	return 0xff000000 | ((rb + drb) & 0xff00ff) | ((g + dg) & 0x00ff00);
}

typedef struct {
	guint32 *buf;
	int stride, W, H, floor_limit;
	double x0, yc, S, f;
} Canvas;

/* One cover: centre offset a (screen pixels at depth 0), depth zc, turned by phi;
 * only the rows by0 to by1 of it (the frame is drawn in bands of rows, so the rows
 * being written stay in the G4's cache and TLB: a column runs down through a page per
 * row or two, more pages than the TLB holds). */
static void draw_cover(Canvas *fr, Tex *t, double a, double zc, double phi, guint bright, Hit *hit, int by0, int by1)
{
	double S = fr->S, f = fr->f, x0 = fr->x0, yc = fr->yc;
	double cs = cos(phi), sn = sin(phi), Z = f + zc;
	double h2 = S / 2;
	double xl = x0 + (a - h2 * cs) * f / (Z - h2 * sn), xr = x0 + (a + h2 * cs) * f / (Z + h2 * sn);
	int c0 = MAX(0, (int)ceil(xl - .5)), c1 = MIN(fr->W - 1, (int)floor(xr - .5));
	int T = t->T;
	const int stride = fr->stride;
	double top_min = 1e9, bot_max = -1e9;
	for (int x = c0; x <= c1; x++) {
		double dx = x + .5 - x0;
		double s = (f * a - dx * Z) / (dx * sn - f * cs);
		int tu = (int)((s / S + .5) * T);
		if (tu < 0)
			tu = 0;
		if (tu >= T)
			tu = T - 1;
		double k = f / (Z + s * sn), h = S * k, top = yc - h / 2, bot = top + h;
		if (top < top_min)
			top_min = top;
		if (bot > bot_max)
			bot_max = bot;
		gint32 step = (gint32)(T * 65536.0 / h);
		const guint32 *col = t->px + tu * T;
		int y0 = MAX(by0, (int)ceil(top - .5)), y1 = MIN(by1, (int)ceil(bot - .5));
		if (y0 < y1) {
			guint32 v = (guint32)((y0 + .5 - top) * step);
			guint32 *d = fr->buf + y0 * stride + x;
			if (bright == 256) {
				for (int y = y0; y < y1; y++, d += stride, v += step) {
					guint vi = v >> 16;
					guint32 p = col[vi < (guint)T ? vi : (guint)T - 1];
					guint pa = p >> 24;
					if (pa == 255)
						*d = p;
					else if (pa)
						*d = blend(*d, p, 256, 256);
				}
			} else {
				for (int y = y0; y < y1; y++, d += stride, v += step) {
					guint vi = v >> 16;
					guint32 p = col[vi < (guint)T ? vi : (guint)T - 1];
					guint pa = p >> 24;
					if (pa == 255)
						*d = scale(p, bright);
					else if (pa)
						*d = blend(*d, p, bright, 256);
				}
			}
		}
		/* The reflection: the picture upside down under the floor, fading out. */
		double rlen = h * .38;
		int r0 = MAX(by0, (int)ceil(bot - .5)), r1 = MIN(MIN(by1, fr->floor_limit), (int)(bot + rlen));
		if (r0 < r1) {
			gint32 rv = (gint32)((r0 + .5 - bot) * step);
			/* Coverage 0.30 at the floor down to nothing, in 16.16 fixed point. */
			gint32 ma = (gint32)(.30 * 256 * 65536 * (1 - (r0 + .5 - bot) / rlen)), dma = (gint32)(.30 * 256 * 65536 / rlen);
			guint32 *rd = fr->buf + r0 * stride + x;
			for (int y = r0; y < r1; y++, rd += stride, rv += step, ma -= dma) {
				int vi = T - 1 - (rv >> 16);
				if (vi < 0 || ma <= 0)
					break;
				guint32 p = col[vi];
				if (!(p >> 24))
					continue;
				guint m = (guint)(ma >> 16);
				*rd = blend(*rd, p, (m * bright) >> 8, m);
			}
		}
	}
	if (hit) {
		hit->xl = xl;
		hit->xr = xr;
		hit->top = top_min;
		hit->bot = bot_max;
	}
}

/* The cover size S from the room there is; covers, reflections and the name below
 * them are centred in the height left over. */
static void layout(Covers *c, int W, int H, double *S, double *yc, double *floor_y, double *text_y)
{
	(void)c;
	double bar = 28, text = 36, refl = .30;
	double s = MIN((H - bar - text - 14) / (1 + refl), W * .30);
	s = CLAMP(s, 48, 300);
	double used = s * (1 + refl) + text + bar;
	double top = MAX(10, (H - used) / 2);
	*S = s;
	*yc = top + s / 2;
	*floor_y = top + s;
	*text_y = *floor_y + s * refl + 2;
}

typedef struct {
	int idx;
	Tex *t;
	double a, zc, phi;
	guint bright;
} Pose;

#define BAND 48

/* full: everything; otherwise the name under the covers is redrawn only when the one
 * in front changes. */
static void render(Covers *c, int W, int H, gboolean full)
{
	ensure_rows(c);
	double S, yc, floor_y, text_y;
	layout(c, W, H, &S, &yc, &floor_y, &text_y);
	int T = MIN(256, MAX(64, ((int)S + 31) / 32 * 32));
	if (T != c->T) {
		c->T = T;
		g_hash_table_remove_all(c->icon_tex);
	}
	int floor_limit = MAX(0, (int)(text_y - 4));
	double bw = MIN(W * .6, 520), bx = (W - bw) / 2, by = MIN(H - 18, text_y + 40), bh = 12;
	int bar_top = MAX(floor_limit, (int)by - 3);
	c->floor_limit = floor_limit;
	c->bar_top = bar_top;
	c->bar_x = bx;
	c->bar_w = bw;
	c->bar_y = by;

	/* Where each cover goes: farthest first, so nearer ones lie over them. */
	int n = c->rows->len, np = 0;
	Pose poses[160];
	if (n) {
		double gap = S * .93, spacing = S * .21;
		int span = (int)((W / 2.0) / (spacing * .8)) + 2;
		int lo = MAX(0, (int)floor(c->pos) - span), hi = MIN(n - 1, (int)ceil(c->pos) + span);
		int order[160], no = 0;
		for (int i = lo; i <= hi && no < 160; i++)
			order[no++] = i;
		for (int i = 0; i < no; i++)
			for (int k = i + 1; k < no; k++)
				if (fabs(order[k] - c->pos) > fabs(order[i] - c->pos)) {
					int t = order[i];
					order[i] = order[k];
					order[k] = t;
				}
		for (int i = 0; i < no; i++) {
			int idx = order[i];
			double d = idx - c->pos, ad = fabs(d), sd = d < 0 ? -1 : 1, cl = MIN(ad, 1.0);
			Pose *p = &poses[np];
			p->a = ad <= 1 ? d * gap : sd * (gap + (ad - 1) * spacing);
			if (fabs(p->a) - S > W / 2.0 + S)
				continue;
			p->idx = idx;
			p->phi = -THETA * cl * sd;
			p->zc = (S / 2) * sin(THETA) * cl;
			p->bright = (guint)(256 * (1 - .28 * cl));
			Entry *e = c->rows->pdata[idx];
			if (e->can_thumb && !e->big_asked && fabs(idx - c->target) < 6)
				thumbs_request(e, TRUE, 256);
			p->t = tex_for(c, e);
			np++;
		}
	}

	gint64 tf = g_get_monotonic_time();
	cairo_surface_flush(c->surf);
	gint64 tc = g_get_monotonic_time();
	c->t_flush += tc - tf;
	guint32 *buf = (guint32 *)cairo_image_surface_get_data(c->surf);
	int stride = cairo_image_surface_get_stride(c->surf) / 4;
	Canvas fr = {buf, stride, W, H, floor_limit, W / 2.0, yc, S, S * 2.4};
	c->nhits = floor_limit > 0 ? MIN(np, 64) : 0;
	/* A band of rows at a time: cleared to black, then every cover's part of it. */
	for (int y0 = 0; y0 < floor_limit; y0 += BAND) {
		int y1 = MIN(floor_limit, y0 + BAND);
		for (int y = y0; y < y1; y++)
			memset(buf + y * stride, 0, W * 4);
		for (int i = 0; i < np; i++) {
			Hit *h = y0 == 0 && i < 64 ? &c->hits[i] : NULL;
			if (h)
				h->idx = poses[i].idx;
			draw_cover(&fr, poses[i].t, poses[i].a, poses[i].zc, poses[i].phi, poses[i].bright, h, y0, y1);
		}
	}
	int ci = (int)floor(c->pos + .5);
	Entry *front = n && ci >= 0 && ci < n ? c->rows->pdata[ci] : NULL;
	gboolean text = full || front != c->shown || c->shown_w != W;
	for (int y = text ? floor_limit : bar_top; y < H; y++)
		memset(buf + y * stride, 0, W * 4);
	cairo_surface_mark_dirty(c->surf);
	gint64 tt = g_get_monotonic_time();
	c->t_covers += tt - tc;
	c->t_mark = tt;

	cairo_t *cr = cairo_create(c->surf);
	if (front && text) {
		if (!c->name_layout) {
			/* Made once; set again only when the one in front changes. */
			c->name_layout = pango_cairo_create_layout(cr);
			c->kind_layout = pango_cairo_create_layout(cr);
			PangoFontDescription *fd = pango_font_description_from_string("Inter Bold 13px");
			pango_layout_set_font_description(c->name_layout, fd);
			pango_font_description_free(fd);
			fd = pango_font_description_from_string("Inter 11px");
			pango_layout_set_font_description(c->kind_layout, fd);
			pango_font_description_free(fd);
			for (int k = 0; k < 2; k++) {
				PangoLayout *l = k ? c->kind_layout : c->name_layout;
				pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_MIDDLE);
				pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
			}
		}
		pango_layout_set_width(c->name_layout, (W - 40) * PANGO_SCALE);
		pango_layout_set_width(c->kind_layout, (W - 40) * PANGO_SCALE);
		pango_layout_set_text(c->name_layout, front->name, -1);
		pango_layout_set_text(c->kind_layout, front->kind, -1);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, 20, text_y);
		pango_cairo_show_layout(cr, c->name_layout);
		cairo_set_source_rgb(cr, .62, .62, .65);
		cairo_move_to(cr, 20, text_y + 18);
		pango_cairo_show_layout(cr, c->kind_layout);
	}
	c->shown = front;
	c->shown_w = W;
	rounded(cr, bx, by, bw, bh, bh / 2);
	cairo_set_source_rgb(cr, .1, .1, .11);
	cairo_fill_preserve(cr);
	cairo_set_source_rgb(cr, .32, .32, .34);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	if (n > 1) {
		double tw = MAX(36, bw * MIN(1.0, 9.0 / n)), tx = bx + (bw - tw) * (c->pos / (n - 1));
		c->thumb_x = tx;
		c->thumb_w = tw;
		rounded(cr, tx + 1, by + 1, tw - 2, bh - 2, (bh - 2) / 2);
		cairo_set_source_rgb(cr, .58, .58, .61);
		cairo_fill(cr);
		cairo_rectangle(cr, tx + 4, by + 2, tw - 8, 1);
		cairo_set_source_rgba(cr, 1, 1, 1, .35);
		cairo_fill(cr);
	} else {
		c->thumb_x = bx;
		c->thumb_w = bw;
	}
	if (!n) {
		PangoLayout *l = pango_cairo_create_layout(cr);
		PangoFontDescription *fd = pango_font_description_from_string("Inter 13px");
		pango_layout_set_font_description(l, fd);
		pango_layout_set_text(l, c->w->loader && !c->w->loader->loaded ? "Loading…" : "No items", -1);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_set_source_rgb(cr, .6, .6, .63);
		cairo_move_to(cr, (W - lw) / 2.0, yc - lh / 2.0);
		pango_cairo_show_layout(cr, l);
		pango_font_description_free(fd);
		g_object_unref(l);
	}
	cairo_destroy(cr);
}

static gint64 cpu_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
	return ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

static gboolean on_draw(GtkWidget *a, cairo_t *cr, Covers *c)
{
	gint64 cpu0 = cpu_us();
	int W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a);
	if (W < 8 || H < 8)
		return TRUE;
	gint64 t0 = g_get_monotonic_time();
	GdkFrameClock *fc = gtk_widget_get_frame_clock(a);
	c->last_draw = fc ? gdk_frame_clock_get_frame_time(fc) : t0;
	gboolean full = FALSE;
	if (!c->surf || c->sw != W || c->sh != H) {
		if (c->surf)
			cairo_surface_destroy(c->surf);
		c->surf = gdk_window_create_similar_image_surface(gtk_widget_get_window(a), CAIRO_FORMAT_RGB24, W, H, 1);
		c->sw = W;
		c->sh = H;
		full = TRUE;
	}
	render(c, W, H, full);
	gint64 tp = g_get_monotonic_time();
	c->t_text += tp - c->t_mark;
	cairo_set_source_surface(cr, c->surf, 0, 0);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_paint(cr);
	c->t_paint += g_get_monotonic_time() - tp;
	c->t_cpu += cpu_us() - cpu0;
	double ms = (g_get_monotonic_time() - t0) / 1000.0;
	if (c->tick || c->demo_id) {
		c->frames++;
		c->draw_ms_sum += ms;
		c->demo_frames++;
		c->demo_ms += ms;
	}
	gint64 now = g_get_monotonic_time();
	if (debug_fps && now - c->fps_since > 2000000) {
		if (c->frames)
			g_printerr("covers: %.1f frames/s, %.1f ms to draw a %dx%d frame (flush %.1f, floor %.1f, covers %.1f, text %.1f, paint %.1f; %.1f ms of it this program's own)\n",
				   c->frames * 1e6 / (now - c->fps_since), c->draw_ms_sum / c->frames, W, H, c->t_flush / 1e3 / c->frames, c->t_bg / 1e3 / c->frames,
				   c->t_covers / 1e3 / c->frames, c->t_text / 1e3 / c->frames, c->t_paint / 1e3 / c->frames, c->t_cpu / 1e3 / c->frames);
		c->frames = 0;
		c->draw_ms_sum = 0;
		c->t_bg = c->t_covers = c->t_paint = c->t_flush = c->t_text = c->t_cpu = 0;
		c->fps_since = now;
	}
	return TRUE;
}

/* ---- Moving ---- */

static gboolean tick(GtkWidget *a, GdkFrameClock *fc, gpointer p)
{
	Covers *c = p;
	gint64 now = gdk_frame_clock_get_frame_time(fc);
	double dt = c->last_us ? (now - c->last_us) / 1e6 : 1 / 60.0;
	c->last_us = now;
	dt = CLAMP(dt, 0, .1);
	double diff = c->target - c->pos;
	double step = diff * (1 - exp(-dt * 9));
	double minstep = dt * 2.5;
	if (fabs(step) < minstep)
		step = copysign(MIN(fabs(diff), minstep), diff);
	c->pos += step;
	if (fabs(c->target - c->pos) < .0005) {
		c->pos = c->target;
		c->tick = 0;
		c->last_us = 0;
		gtk_widget_queue_draw(a);
		return G_SOURCE_REMOVE;
	}
	/* About 30 frames a second at most: smooth enough, and the rest of the G4 (making
	 * the previews, say) gets its turn. */
	if (now - c->last_draw >= 31000) {
		/* Only the rows that change: the covers, and the scroll bar; the name too
		 * when another item comes to the front. */
		int ci = (int)floor(c->pos + .5);
		if (ci != c->last_ci || !c->floor_limit) {
			c->last_ci = ci;
			gtk_widget_queue_draw(a);
		} else {
			int W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a);
			gtk_widget_queue_draw_area(a, 0, 0, W, c->floor_limit);
			gtk_widget_queue_draw_area(a, 0, c->bar_top, W, H - c->bar_top);
		}
	}
	return G_SOURCE_CONTINUE;
}

static void animate_to(Covers *c, double target)
{
	ensure_rows(c);
	int n = c->rows->len;
	c->target = CLAMP(target, 0, MAX(0, n - 1));
	if (!c->placed) {
		c->pos = c->target;
		c->placed = TRUE;
		gtk_widget_queue_draw(c->area);
		return;
	}
	if (!c->tick && fabs(c->target - c->pos) > .0005) {
		c->last_us = 0;
		c->tick = gtk_widget_add_tick_callback(c->area, tick, c, NULL);
	}
	gtk_widget_queue_draw(c->area);
}

/* The list's choice moves the covers; the covers' moves choose in the list. */
static void select_index(Covers *c, int idx)
{
	ensure_rows(c);
	if (idx < 0 || idx >= (int)c->rows->len)
		return;
	GtkTreeView *tv = GTK_TREE_VIEW(c->list);
	GtkTreePath *p = gtk_tree_path_new_from_indices(idx, -1);
	c->syncing = TRUE;
	gtk_tree_view_set_cursor(tv, p, NULL, FALSE);
	gtk_tree_view_scroll_to_cell(tv, p, NULL, FALSE, 0, 0);
	c->syncing = FALSE;
	gtk_tree_path_free(p);
	animate_to(c, idx);
}

static int selected_index(Covers *c)
{
	GtkTreeModel *m;
	GList *rows = gtk_tree_selection_get_selected_rows(gtk_tree_view_get_selection(GTK_TREE_VIEW(c->list)), &m);
	int idx = -1;
	if (rows) {
		GtkTreePath *p = rows->data;
		idx = gtk_tree_path_get_indices(p)[0];
	}
	g_list_free_full(rows, (GDestroyNotify)gtk_tree_path_free);
	return idx;
}

static void on_list_sel(GtkTreeSelection *s, Covers *c)
{
	(void)s;
	if (c->syncing)
		return;
	int idx = selected_index(c);
	if (idx >= 0)
		animate_to(c, idx);
}

gboolean covers_key(Covers *c, GdkEventKey *e)
{
	ensure_rows(c);
	int n = c->rows->len;
	if (!n)
		return FALSE;
	int cur = selected_index(c);
	if (cur < 0)
		cur = (int)floor(c->target + .5);
	if (e->keyval == GDK_KEY_Left)
		select_index(c, MAX(0, cur - 1));
	else if (e->keyval == GDK_KEY_Right)
		select_index(c, MIN(n - 1, cur + 1));
	else
		return FALSE;
	return TRUE;
}

static int hit_cover(Covers *c, double x, double y)
{
	for (int i = c->nhits - 1; i >= 0; i--) {
		Hit *h = &c->hits[i];
		if (x >= h->xl && x < h->xr && y >= h->top && y < h->bot)
			return h->idx;
	}
	return -1;
}

static void bar_to(Covers *c, double x)
{
	ensure_rows(c);
	int n = c->rows->len;
	if (n < 2)
		return;
	double room = c->bar_w - c->thumb_w;
	double f = room > 0 ? (x - c->drag_off - c->bar_x) / room : 0;
	select_index(c, (int)floor(CLAMP(f, 0, 1) * (n - 1) + .5));
}

static gboolean on_press(GtkWidget *a, GdkEventButton *ev, Covers *c)
{
	(void)a;
	gtk_widget_grab_focus(c->list);
	if (ev->y >= c->bar_y - 4 && ev->x >= c->bar_x && ev->x <= c->bar_x + c->bar_w) {
		if (ev->type != GDK_BUTTON_PRESS || ev->button != 1)
			return TRUE;
		if (ev->x >= c->thumb_x && ev->x <= c->thumb_x + c->thumb_w) {
			c->drag_bar = TRUE;
			c->drag_off = ev->x - c->thumb_x;
		} else {
			int cur = (int)floor(c->target + .5);
			select_index(c, cur + (ev->x < c->thumb_x ? -7 : 7));
		}
		return TRUE;
	}
	int idx = hit_cover(c, ev->x, ev->y);
	if (idx < 0)
		return TRUE;
	if (ev->button == 3 && ev->type == GDK_BUTTON_PRESS) {
		select_index(c, idx);
		win_popup_menu(c->w, (GdkEvent *)ev, TRUE);
		return TRUE;
	}
	if (ev->button != 1)
		return TRUE;
	if (ev->type == GDK_2BUTTON_PRESS && idx == (int)floor(c->pos + .5)) {
		ensure_rows(c);
		GList *l = g_list_prepend(NULL, c->rows->pdata[idx]);
		win_open(c->w, l, FALSE);
		g_list_free(l);
		return TRUE;
	}
	if (ev->type == GDK_BUTTON_PRESS)
		select_index(c, idx);
	return TRUE;
}

static gboolean on_motion(GtkWidget *a, GdkEventMotion *ev, Covers *c)
{
	(void)a;
	if (c->drag_bar)
		bar_to(c, ev->x);
	return TRUE;
}

static gboolean on_release(GtkWidget *a, GdkEventButton *ev, Covers *c)
{
	(void)a;
	(void)ev;
	c->drag_bar = FALSE;
	return TRUE;
}

static gboolean on_scroll(GtkWidget *a, GdkEventScroll *ev, Covers *c)
{
	(void)a;
	int cur = selected_index(c);
	if (cur < 0)
		cur = (int)floor(c->target + .5);
	int d = 0;
	if (ev->direction == GDK_SCROLL_UP || ev->direction == GDK_SCROLL_LEFT)
		d = -1;
	else if (ev->direction == GDK_SCROLL_DOWN || ev->direction == GDK_SCROLL_RIGHT)
		d = 1;
	else if (ev->direction == GDK_SCROLL_SMOOTH) {
		double v = fabs(ev->delta_x) > fabs(ev->delta_y) ? ev->delta_x : ev->delta_y;
		d = v > .3 ? 1 : v < -.3 ? -1 : 0;
	}
	if (d)
		select_index(c, cur + d);
	return TRUE;
}

/* ---- Model ---- */

static void on_rows(Covers *c)
{
	c->dirty = TRUE;
	c->shown = NULL;
	gtk_widget_queue_draw(c->area);
}

static void on_inserted(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, Covers *c)
{
	(void)m;
	(void)it;
	if (gtk_tree_path_get_depth(p) == 1)
		on_rows(c);
}

static void on_deleted(GtkTreeModel *m, GtkTreePath *p, Covers *c)
{
	(void)m;
	if (gtk_tree_path_get_depth(p) == 1)
		on_rows(c);
}

static void on_reordered(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, gpointer o, Covers *c)
{
	(void)m;
	(void)it;
	(void)o;
	if (gtk_tree_path_get_depth(p) == 0) {
		on_rows(c);
		int idx = selected_index(c);
		if (idx >= 0)
			animate_to(c, idx);
	}
}

static void on_changed(GtkTreeModel *m, GtkTreePath *p, GtkTreeIter *it, Covers *c)
{
	(void)m;
	(void)it;
	if (gtk_tree_path_get_depth(p) == 1) {
		int i = gtk_tree_path_get_indices(p)[0];
		c->shown = NULL;
		if (fabs(i - c->pos) < 12)
			gtk_widget_queue_draw(c->area);
	}
}

void covers_set_model(Covers *c, GtkTreeModel *m)
{
	if (c->model) {
		for (int i = 0; i < 4; i++)
			g_signal_handler_disconnect(c->model, c->sig[i]);
		g_object_unref(c->model);
	}
	c->model = m ? g_object_ref(m) : NULL;
	if (m) {
		c->sig[0] = g_signal_connect(m, "row-inserted", G_CALLBACK(on_inserted), c);
		c->sig[1] = g_signal_connect(m, "row-deleted", G_CALLBACK(on_deleted), c);
		c->sig[2] = g_signal_connect(m, "rows-reordered", G_CALLBACK(on_reordered), c);
		c->sig[3] = g_signal_connect(m, "row-changed", G_CALLBACK(on_changed), c);
	}
	gtk_tree_view_set_model(GTK_TREE_VIEW(c->list), m);
	c->dirty = TRUE;
	c->shown = NULL;
	c->pos = c->target = 0;
	c->placed = FALSE;
	if (c->tick) {
		gtk_widget_remove_tick_callback(c->area, c->tick);
		c->tick = 0;
	}
	gtk_widget_queue_draw(c->area);
}

GtkTreeView *covers_list(Covers *c)
{
	return GTK_TREE_VIEW(c->list);
}

/* ---- --demo: glide along for a while and report the frame rate ---- */

static gboolean demo_step(gpointer p)
{
	Covers *c = p;
	if (!g_list_find(windows, c->w)) {
		c->demo_id = 0;
		return G_SOURCE_REMOVE;
	}
	ensure_rows(c);
	int n = c->rows->len;
	gint64 now = g_get_monotonic_time();
	if (!c->demo_start && n > 1) {
		c->demo_start = now;
		c->demo_frames = 0;
		c->demo_ms = 0;
		c->placed = TRUE;
	}
	if (now >= c->demo_end && c->demo_start) {
		double secs = (now - c->demo_start) / 1e6;
		g_printerr("covers demo: %d frames in %.1f s = %.1f frames/s; %.1f ms to draw a frame (%dx%d, %d items)\n", c->demo_frames, secs,
			   c->demo_frames / secs, c->demo_frames ? c->demo_ms / c->demo_frames : 0, c->sw, c->sh, n);
		c->demo_id = 0;
		return G_SOURCE_REMOVE;
	}
	if (n < 2)
		return G_SOURCE_CONTINUE;
	int cur = (int)floor(c->target + .5), to = cur + c->demo_dir;
	if (to < 0 || to >= n) {
		c->demo_dir = -c->demo_dir;
		to = cur + c->demo_dir;
	}
	select_index(c, to);
	return G_SOURCE_CONTINUE;
}

void covers_demo(Covers *c, int seconds)
{
	c->demo_dir = 1;
	c->demo_start = 0;
	c->demo_end = g_get_monotonic_time() + (gint64)(seconds + 2) * 1000000;
	if (!c->demo_id)
		c->demo_id = g_timeout_add(260, demo_step, c);
}

/* ---- Making it ---- */

/* The cover area gets an X window of its own, painted directly: every frame is a
 * whole opaque picture, and GTK's double buffering would have the X server make,
 * fill and copy a pixmap per frame, which on the G4 costs more than drawing it. */
static void on_area_realize(GtkWidget *a, Covers *c)
{
	(void)c;
	if (g_getenv("G4_FILES_BUFFERED"))
		return;
	GdkWindow *win = gtk_widget_get_window(a);
	if (win && gdk_window_ensure_native(win)) {
		G_GNUC_BEGIN_IGNORE_DEPRECATIONS
		gtk_widget_set_double_buffered(a, FALSE);
		G_GNUC_END_IGNORE_DEPRECATIONS
	}
}

static void on_paned_size(GtkWidget *p, GdkRectangle *r, Covers *c)
{
	if (c->paned == p && !g_object_get_data(G_OBJECT(p), "placed") && r->height > 100) {
		g_object_set_data(G_OBJECT(p), "placed", GINT_TO_POINTER(1));
		gtk_paned_set_position(GTK_PANED(p), (int)(r->height * .58));
	}
}

Covers *covers_new(Win *w)
{
	Covers *c = g_new0(Covers, 1);
	c->w = w;
	c->T = 0;
	c->icon_tex = g_hash_table_new_full(g_icon_hash, (GEqualFunc)g_icon_equal, g_object_unref, (GDestroyNotify)tex_free);
	c->paned = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
	add_class(c->paned, "covers-pane");
	c->area = gtk_drawing_area_new();
	gtk_widget_set_size_request(c->area, -1, 160);
	gtk_widget_add_events(c->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK |
					       GDK_SMOOTH_SCROLL_MASK);
	g_signal_connect(c->area, "draw", G_CALLBACK(on_draw), c);
	g_signal_connect_after(c->area, "realize", G_CALLBACK(on_area_realize), c);
	g_signal_connect(c->area, "button-press-event", G_CALLBACK(on_press), c);
	g_signal_connect(c->area, "motion-notify-event", G_CALLBACK(on_motion), c);
	g_signal_connect(c->area, "button-release-event", G_CALLBACK(on_release), c);
	g_signal_connect(c->area, "scroll-event", G_CALLBACK(on_scroll), c);
	gtk_paned_pack1(GTK_PANED(c->paned), c->area, TRUE, FALSE);
	c->list_sw = gtk_scrolled_window_new(NULL, NULL);
	add_class(c->list_sw, "content");
	c->list = gtk_tree_view_new();
	list_columns_add(w, GTK_TREE_VIEW(c->list), TRUE);
	g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(c->list)), "changed", G_CALLBACK(on_list_sel), c);
	gtk_container_add(GTK_CONTAINER(c->list_sw), c->list);
	gtk_widget_set_size_request(c->list_sw, -1, 80);
	gtk_paned_pack2(GTK_PANED(c->paned), c->list_sw, TRUE, FALSE);
	g_signal_connect(c->paned, "size-allocate", G_CALLBACK(on_paned_size), c);
	c->fps_since = g_get_monotonic_time();
	return c;
}

GtkWidget *covers_widget(Covers *c)
{
	return c->paned;
}

/* The window is closing: let go of the frame and the textures (the session's copy
 * of Files outlives its windows). */
void covers_free(Covers *c)
{
	if (c->demo_id)
		g_source_remove(c->demo_id);
	c->demo_id = 0;
	g_clear_pointer(&c->surf, cairo_surface_destroy);
	g_hash_table_remove_all(c->icon_tex);
	g_clear_object(&c->name_layout);
	g_clear_object(&c->kind_layout);
	g_clear_pointer(&c->rows, g_ptr_array_unref);
	c->shown = NULL;
}
