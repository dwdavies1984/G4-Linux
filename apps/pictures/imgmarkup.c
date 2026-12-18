/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Markup on a picture: the picture fitted to the window, what's drawn on it, and its
 * turns, crop and size, changed as they're made and undone in order. Nothing touches
 * the file until Done (into the file) or Duplicate (a copy beside it). Then, in the
 * background, the picture is decoded in full, turned, cropped and sized as it was
 * here, the shapes drawn on it at full size, and it's saved in its own format.
 *
 * A JPEG that has only been turned is turned without being decoded at all (jpegtran,
 * losslessly, its camera details kept), as long as its size fits JPEG's blocks. */
#include "pictures.h"
#include "imgmarkup.h"
#include "markup.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PREVIEW_BOX 1400        /* the copy worked on while marking up */

typedef enum { OP_TURN, OP_CROP, OP_SIZE } OpKind;

typedef struct {
	OpKind kind;
	int quarters;           /* clockwise */
	double x0, y0, x1, y1;  /* crop, in the picture's pixels as they were */
	int w, h;               /* size */
} Op;

typedef struct {
	guint ops;              /* how many ops there were */
	GPtrArray *shapes;
} Step;

struct ImgMarkup {
	GtkWindow *win;
	char *path;
	ImgMarkupDone done;
	gpointer data;
	Markup *mk;
	GtkWidget *canvas, *bar;
	GdkPixbuf *base;        /* the picture, upright, at most PREVIEW_BOX */
	double base_k;          /* base pixels for each of the picture's own */
	int full_w, full_h;     /* the picture's own size, upright */
	GArray *ops;            /* Op */
	GQueue undo;            /* Step* */
	cairo_surface_t *work;  /* base with the ops done: what's shown */
	int cur_w, cur_h;       /* the picture's size now (in its own pixels) */
	double ox, oy, k;       /* where it's drawn, and screen pixels for each of its pixels */
	gboolean pressed, saving;
};

/* ---- The picture as it is now ---- */

static void op_point(const Op *o, int w, int h, double *x, double *y)
{
	double px = *x, py = *y;
	if (o->kind == OP_TURN) {
		int q = ((o->quarters % 4) + 4) % 4;
		for (int i = 0; i < q; i++) {
			/* A quarter turn clockwise: (x, y) -> (h - y, x). */
			double nx = h - py, ny = px;
			px = nx;
			py = ny;
			int t = w;
			w = h;
			h = t;
		}
	} else if (o->kind == OP_CROP) {
		px -= o->x0;
		py -= o->y0;
	} else if (o->kind == OP_SIZE) {
		px *= (double)o->w / MAX(w, 1);
		py *= (double)o->h / MAX(h, 1);
	}
	*x = px;
	*y = py;
}

static void op_size(const Op *o, int *w, int *h)
{
	if (o->kind == OP_TURN && (((o->quarters % 4) + 4) % 2)) {
		int t = *w;
		*w = *h;
		*h = t;
	} else if (o->kind == OP_CROP) {
		*w = (int)round(o->x1 - o->x0);
		*h = (int)round(o->y1 - o->y0);
	} else if (o->kind == OP_SIZE) {
		*w = o->w;
		*h = o->h;
	}
}

/* Do the ops to a pixbuf whose pixels are scale times the picture's own. */
static GdkPixbuf *apply_ops(GdkPixbuf *src, GArray *ops, double scale)
{
	GdkPixbuf *p = g_object_ref(src);
	for (guint i = 0; i < ops->len; i++) {
		Op *o = &g_array_index(ops, Op, i);
		GdkPixbuf *n = NULL;
		if (o->kind == OP_TURN) {
			int q = ((o->quarters % 4) + 4) % 4;
			n = q ? gdk_pixbuf_rotate_simple(p, q == 1 ? GDK_PIXBUF_ROTATE_CLOCKWISE : q == 2 ? GDK_PIXBUF_ROTATE_UPSIDEDOWN
							 : GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE) : g_object_ref(p);
		} else if (o->kind == OP_CROP) {
			int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p);
			int x0 = CLAMP((int)round(o->x0 * scale), 0, w - 1), y0 = CLAMP((int)round(o->y0 * scale), 0, h - 1);
			int x1 = CLAMP((int)round(o->x1 * scale), x0 + 1, w), y1 = CLAMP((int)round(o->y1 * scale), y0 + 1, h);
			GdkPixbuf *sub = gdk_pixbuf_new_subpixbuf(p, x0, y0, x1 - x0, y1 - y0);
			n = gdk_pixbuf_copy(sub);
			g_object_unref(sub);
		} else {
			n = gdk_pixbuf_scale_simple(p, MAX(1, (int)round(o->w * scale)), MAX(1, (int)round(o->h * scale)),
						    GDK_INTERP_BILINEAR);
		}
		g_object_unref(p);
		p = n;
	}
	return p;
}

static void refresh_work(ImgMarkup *im)
{
	g_clear_pointer(&im->work, cairo_surface_destroy);
	GdkPixbuf *p = apply_ops(im->base, im->ops, im->base_k);
	im->work = gdk_cairo_surface_create_from_pixbuf(p, 1, NULL);
	g_object_unref(p);
	im->cur_w = im->full_w;
	im->cur_h = im->full_h;
	for (guint i = 0; i < im->ops->len; i++)
		op_size(&g_array_index(im->ops, Op, i), &im->cur_w, &im->cur_h);
	gtk_widget_queue_draw(im->canvas);
}

/* ---- Undo: each step keeps the shapes as they were ---- */

static void step_free(Step *s)
{
	g_ptr_array_unref(s->shapes);
	g_free(s);
}

static void checkpoint(ImgMarkup *im)
{
	Step *s = g_new0(Step, 1);
	s->ops = im->ops->len;
	s->shapes = markup_save_shapes(im->mk);
	g_queue_push_head(&im->undo, s);
	markup_set_can_undo(im->mk, TRUE);
}

static void mk_undo(gpointer data)
{
	ImgMarkup *im = data;
	Step *s = g_queue_pop_head(&im->undo);
	if (s) {
		/* Back to before the last turn, crop or size, shapes and all. */
		g_array_set_size(im->ops, s->ops);
		markup_restore_shapes(im->mk, s->shapes);
		step_free(s);
		refresh_work(im);
	} else {
		markup_undo_shape(im->mk);
	}
	markup_set_can_undo(im->mk, !g_queue_is_empty(&im->undo));
}

/* An op done: the shapes go with the picture. */
typedef struct {
	Op op;
	int w, h;
} OpCtx;

static void move_point(double *x, double *y, gpointer d)
{
	OpCtx *c = d;
	op_point(&c->op, c->w, c->h, x, y);
}

static void add_op(ImgMarkup *im, Op op)
{
	checkpoint(im);
	OpCtx c = {op, im->cur_w, im->cur_h};
	double ws = op.kind == OP_SIZE ? (double)op.w / MAX(im->cur_w, 1) : 1;
	markup_transform(im->mk, move_point, &c, ws);
	g_array_append_val(im->ops, op);
	refresh_work(im);
}

static void mk_rotate(gpointer data)
{
	Op o = {OP_TURN, -1, 0, 0, 0, 0, 0, 0};
	add_op(data, o);
}

static void mk_crop(gpointer data, int page, double x0, double y0, double x1, double y1)
{
	(void)page;
	ImgMarkup *im = data;
	x0 = CLAMP(x0, 0, im->cur_w); x1 = CLAMP(x1, 0, im->cur_w);
	y0 = CLAMP(y0, 0, im->cur_h); y1 = CLAMP(y1, 0, im->cur_h);
	if (x1 - x0 < 2 || y1 - y0 < 2)
		return;
	Op o = {OP_CROP, 0, round(x0), round(y0), round(x1), round(y1), 0, 0};
	add_op(im, o);
}

static void on_size_w(GtkSpinButton *s, GtkSpinButton *other)
{
	if (g_object_get_data(G_OBJECT(s), "busy"))
		return;
	double ratio = *(double *)g_object_get_data(G_OBJECT(s), "ratio");
	g_object_set_data(G_OBJECT(other), "busy", GINT_TO_POINTER(1));
	gtk_spin_button_set_value(other, round(gtk_spin_button_get_value(s) * ratio));
	g_object_set_data(G_OBJECT(other), "busy", NULL);
}

static void mk_size(gpointer data)
{
	ImgMarkup *im = data;
	GtkWidget *d = gtk_dialog_new_with_buttons("Adjust Size", im->win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 8);
	gtk_grid_set_column_spacing(GTK_GRID(g), 8);
	gtk_container_set_border_width(GTK_CONTAINER(g), 14);
	GtkWidget *sw = gtk_spin_button_new_with_range(1, 20000, 1), *sh = gtk_spin_button_new_with_range(1, 20000, 1);
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(sw), im->cur_w);
	gtk_spin_button_set_value(GTK_SPIN_BUTTON(sh), im->cur_h);
	gtk_entry_set_activates_default(GTK_ENTRY(sw), TRUE);
	gtk_entry_set_activates_default(GTK_ENTRY(sh), TRUE);
	/* The shape kept: one follows the other. */
	static double hw, wh;
	hw = (double)im->cur_h / MAX(im->cur_w, 1);
	wh = (double)im->cur_w / MAX(im->cur_h, 1);
	g_object_set_data(G_OBJECT(sw), "ratio", &hw);
	g_object_set_data(G_OBJECT(sh), "ratio", &wh);
	g_signal_connect(sw, "value-changed", G_CALLBACK(on_size_w), sh);
	g_signal_connect(sh, "value-changed", G_CALLBACK(on_size_w), sw);
	gtk_grid_attach(GTK_GRID(g), gtk_label_new("Width:"), 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), sw, 1, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), gtk_label_new("pixels"), 2, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), gtk_label_new("Height:"), 0, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), sh, 1, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), gtk_label_new("pixels"), 2, 1, 1, 1);
	gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), g);
	gtk_widget_show_all(g);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		int nw = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(sw)), nh = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(sh));
		if (nw != im->cur_w || nh != im->cur_h) {
			Op o = {OP_SIZE, 0, 0, 0, 0, 0, nw, nh};
			add_op(im, o);
		}
	}
	gtk_widget_destroy(d);
}

/* ---- Drawing and the pointer ---- */

static gboolean draw_canvas(GtkWidget *wd, cairo_t *cr, ImgMarkup *im)
{
	int vw = gtk_widget_get_allocated_width(wd), vh = gtk_widget_get_allocated_height(wd);
	GdkRGBA bg = {.925, .925, .937, 1};
	gtk_style_context_lookup_color(gtk_widget_get_style_context(wd), "g4_window", &bg);   /* (Light or Dark) */
	gdk_cairo_set_source_rgba(cr, &bg);
	cairo_paint(cr);
	if (!im->work)
		return TRUE;
	int sw = cairo_image_surface_get_width(im->work), sh = cairo_image_surface_get_height(im->work);
	/* Fitted, in a margin, never bigger than it is. */
	double fit = MIN((vw - 40.0) / im->cur_w, (vh - 40.0) / im->cur_h);
	im->k = MIN(fit, (double)sw / MAX(im->cur_w, 1) * 2);
	if (im->k <= 0)
		return TRUE;
	im->ox = floor((vw - im->cur_w * im->k) / 2);
	im->oy = floor((vh - im->cur_h * im->k) / 2);
	cairo_save(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .18);
	cairo_rectangle(cr, im->ox - 1, im->oy, im->cur_w * im->k + 2, im->cur_h * im->k + 2);
	cairo_fill(cr);
	cairo_translate(cr, im->ox, im->oy);
	cairo_scale(cr, im->cur_w * im->k / sw, im->cur_h * im->k / sh);
	cairo_set_source_surface(cr, im->work, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	cairo_restore(cr);
	cairo_save(cr);
	cairo_rectangle(cr, im->ox, im->oy, im->cur_w * im->k, im->cur_h * im->k);
	cairo_clip(cr);
	cairo_translate(cr, im->ox, im->oy);
	cairo_scale(cr, im->k, im->k);
	markup_draw(im->mk, cr, 0, im->k);
	cairo_restore(cr);
	if (im->saving) {
		PangoLayout *l = gtk_widget_create_pango_layout(wd, "Saving…");
		int tw, th;
		pango_layout_get_pixel_size(l, &tw, &th);
		cairo_set_source_rgba(cr, 0, 0, 0, .6);
		cairo_rectangle(cr, (vw - tw) / 2.0 - 12, vh - th - 30, tw + 24, th + 12);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, (vw - tw) / 2.0, vh - th - 24);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	return TRUE;
}

static gboolean canvas_press(GtkWidget *wd, GdkEventButton *e, ImgMarkup *im)
{
	gtk_widget_grab_focus(wd);
	if (e->button != 1 || e->type != GDK_BUTTON_PRESS || im->k <= 0 || im->saving)
		return FALSE;
	int before = markup_shapes(im->mk)->len;
	GPtrArray *snap = markup_save_shapes(im->mk);
	im->pressed = markup_press(im->mk, 0, (e->x - im->ox) / im->k, (e->y - im->oy) / im->k, im->k);
	/* A new shape (or a moved one) is a step undo takes back. */
	if (im->pressed || (int)markup_shapes(im->mk)->len != before) {
		Step *s = g_new0(Step, 1);
		s->ops = im->ops->len;
		s->shapes = snap;
		g_queue_push_head(&im->undo, s);
		snap = NULL;
	}
	if (snap)
		g_ptr_array_unref(snap);
	gtk_widget_queue_draw(wd);
	return TRUE;
}

static gboolean canvas_motion(GtkWidget *wd, GdkEventMotion *e, ImgMarkup *im)
{
	(void)wd;
	if (im->pressed && (e->state & GDK_BUTTON1_MASK))
		markup_drag(im->mk, (e->x - im->ox) / im->k, (e->y - im->oy) / im->k);
	return TRUE;
}

static gboolean canvas_release(GtkWidget *wd, GdkEventButton *e, ImgMarkup *im)
{
	(void)wd;
	if (im->pressed && e->button == 1)
		markup_release(im->mk, (e->x - im->ox) / im->k, (e->y - im->oy) / im->k);
	im->pressed = FALSE;
	markup_set_can_undo(im->mk, !g_queue_is_empty(&im->undo));
	return TRUE;
}

static void mk_redraw(gpointer data) { gtk_widget_queue_draw(((ImgMarkup *)data)->canvas); }

/* ---- Saving ---- */

/* Where a file is written before it takes the place of dest: beside it, hidden (".name.what"),
 * so a folder shown in Files doesn't flash a half-made file. */
static char *hidden_beside(const char *dest, const char *what)
{
	g_autofree char *dir = g_path_get_dirname(dest), *base = g_path_get_basename(dest);
	g_autofree char *name = g_strdup_printf(".%s.%s", base, what);
	return g_build_filename(dir, name, NULL);
}


typedef struct {
	char *src, *dest;
	GArray *ops;
	GPtrArray *shapes;
	int full_w, full_h;
} SaveJob;

static void job_free(SaveJob *j)
{
	g_free(j->src);
	g_free(j->dest);
	g_array_unref(j->ops);
	g_ptr_array_unref(j->shapes);
	g_free(j);
}

static const char *format_of(const char *path)
{
	g_autofree char *low = g_ascii_strdown(path, -1);
	if (g_str_has_suffix(low, ".jpg") || g_str_has_suffix(low, ".jpeg") || g_str_has_suffix(low, ".jpe"))
		return "jpeg";
	if (g_str_has_suffix(low, ".png"))
		return "png";
	if (g_str_has_suffix(low, ".tif") || g_str_has_suffix(low, ".tiff"))
		return "tiff";
	if (g_str_has_suffix(low, ".bmp"))
		return "bmp";
	return NULL;
}

/* The camera's orientation tag in a JPEG: where its value is (and, above bit 40, that
 * it's big-endian), to set it upright; or -1. */
static gint64 exif_orientation_at(const guchar *d, gsize n, int *value)
{
	if (n < 4 || d[0] != 0xff || d[1] != 0xd8)
		return -1;
	gsize i = 2;
	while (i + 4 < n && d[i] == 0xff) {
		int marker = d[i + 1], len = d[i + 2] << 8 | d[i + 3];
		if (marker == 0xe1 && i + 10 < n && !memcmp(d + i + 4, "Exif\0\0", 6)) {
			gsize t = i + 10;
			if (t + 8 > n)
				return -1;
			gboolean le = d[t] == 'I';
#define U16(p) (le ? (guint)((d)[p] | (d)[(p) + 1] << 8) : (guint)((d)[p] << 8 | (d)[(p) + 1]))
#define U32(p) (le ? ((guint32)(d)[p] | (guint32)(d)[(p) + 1] << 8 | (guint32)(d)[(p) + 2] << 16 | (guint32)(d)[(p) + 3] << 24) \
		    : ((guint32)(d)[p] << 24 | (guint32)(d)[(p) + 1] << 16 | (guint32)(d)[(p) + 2] << 8 | (guint32)(d)[(p) + 3]))
			gsize ifd = t + U32(t + 4);
			if (ifd + 2 > n)
				return -1;
			guint count = U16(ifd);
			for (guint k = 0; k < count && ifd + 2 + k * 12 + 12 <= n; k++) {
				gsize e = ifd + 2 + k * 12;
				if (U16(e) == 0x0112) {
					*value = (int)U16(e + 8);
					return (gint64)(e + 8) | (le ? 0 : G_GINT64_CONSTANT(1) << 40);
				}
			}
#undef U16
#undef U32
			return -1;
		}
		if (marker == 0xda)
			break;
		i += 2 + len;
	}
	return -1;
}

/* Only turns, on a JPEG: jpegtran, losslessly, then its orientation set upright. */
static gboolean turn_losslessly(SaveJob *j, GError **error)
{
	if (g_strcmp0(format_of(j->src), "jpeg") || g_strcmp0(format_of(j->dest), "jpeg") || j->shapes->len || !j->ops->len)
		return FALSE;
	int q = 0;
	for (guint i = 0; i < j->ops->len; i++) {
		Op *o = &g_array_index(j->ops, Op, i);
		if (o->kind != OP_TURN)
			return FALSE;
		q += o->quarters;
	}
	g_autofree char *jt = g_find_program_in_path("jpegtran");
	gchar *data = NULL;
	gsize len = 0;
	if (!jt || !g_file_get_contents(j->src, &data, &len, NULL))
		return FALSE;
	int orient = 1;
	gint64 at = exif_orientation_at((guchar *)data, len, &orient);
	g_free(data);
	/* The camera's own turn, added (mirrored ones are decoded and saved instead). */
	static const int camera_quarters[9] = {0, 0, -1, 2, -1, -1, 1, -1, 3};
	if (orient < 1 || orient > 8 || camera_quarters[orient] < 0)
		return FALSE;
	int total = (((q + camera_quarters[orient]) % 4) + 4) % 4;
	g_autofree char *tmp = hidden_beside(j->dest, "turning");
	char deg[8];
	g_snprintf(deg, sizeof deg, "%d", total * 90);
	const char *argv[] = {jt, "-copy", "all", "-perfect", "-rotate", deg, "-outfile", tmp, j->src, NULL};
	const char *argv0[] = {jt, "-copy", "all", "-outfile", tmp, j->src, NULL};
	int status = 0;
	if (!g_spawn_sync(NULL, (char **)(total ? argv : argv0), NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
			  NULL, NULL, NULL, NULL, &status, NULL) || !g_spawn_check_wait_status(status, NULL)) {
		/* Not a size jpegtran can turn without losing an edge: decoded instead. */
		g_unlink(tmp);
		return FALSE;
	}
	if (at >= 0 && g_file_get_contents(tmp, &data, &len, NULL)) {
		int v;
		gint64 at2 = exif_orientation_at((guchar *)data, len, &v);
		if (at2 >= 0) {
			gsize off = (gsize)(at2 & G_GINT64_CONSTANT(0xffffffffff));
			gboolean be = (at2 >> 40) & 1;
			data[off] = be ? 0 : 1;
			data[off + 1] = be ? 1 : 0;
			g_file_set_contents(tmp, data, (gssize)len, NULL);
		}
		g_free(data);
	}
	if (g_rename(tmp, j->dest) != 0) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno), "%s", g_strerror(errno));
		g_unlink(tmp);
		return FALSE;
	}
	return TRUE;
}

static void save_thread(GTask *task, gpointer src, gpointer data, GCancellable *c)
{
	(void)src; (void)c;
	SaveJob *j = data;
	GError *e = NULL;
	if (turn_losslessly(j, &e)) {
		g_task_return_boolean(task, TRUE);
		return;
	}
	if (e) {
		g_task_return_error(task, e);
		return;
	}
	GdkPixbuf *full = pic_decode_now(j->src, 0, &e);
	if (!full) {
		g_task_return_error(task, e);
		return;
	}
	double scale = (double)gdk_pixbuf_get_width(full) / MAX(j->full_w, 1);
	GdkPixbuf *done = apply_ops(full, j->ops, scale);
	g_object_unref(full);
	if (j->shapes->len) {
		int w = gdk_pixbuf_get_width(done), h = gdk_pixbuf_get_height(done);
		cairo_surface_t *s = cairo_image_surface_create(gdk_pixbuf_get_has_alpha(done) ? CAIRO_FORMAT_ARGB32
												 : CAIRO_FORMAT_RGB24, w, h);
		cairo_t *cr = cairo_create(s);
		gdk_cairo_set_source_pixbuf(cr, done, 0, 0);
		cairo_paint(cr);
		cairo_scale(cr, scale, scale);
		for (guint i = 0; i < j->shapes->len; i++)
			mk_shape_draw(cr, j->shapes->pdata[i]);
		cairo_destroy(cr);
		g_object_unref(done);
		done = gdk_pixbuf_get_from_surface(s, 0, 0, w, h);
		cairo_surface_destroy(s);
	}
	const char *fmt = format_of(j->dest);
	g_autofree char *tmp = hidden_beside(j->dest, "saving");
	gboolean ok = !g_strcmp0(fmt, "jpeg") ? gdk_pixbuf_save(done, tmp, "jpeg", &e, "quality", "92", NULL)
						: gdk_pixbuf_save(done, tmp, fmt ? fmt : "png", &e, NULL);
	g_object_unref(done);
	if (ok && g_rename(tmp, j->dest) != 0) {
		ok = FALSE;
		g_set_error(&e, G_FILE_ERROR, g_file_error_from_errno(errno), "%s", g_strerror(errno));
	}
	if (!ok) {
		g_unlink(tmp);
		g_task_return_error(task, e);
		return;
	}
	g_task_return_boolean(task, TRUE);
}

static void saved(GObject *srcobj, GAsyncResult *r, gpointer data)
{
	(void)srcobj;
	ImgMarkup *im = data;
	GError *e = NULL;
	SaveJob *j = g_task_get_task_data(G_TASK(r));
	g_autofree char *dest = g_strdup(j->dest);
	gboolean ok = g_task_propagate_boolean(G_TASK(r), &e);
	im->saving = FALSE;
	gtk_widget_queue_draw(im->canvas);
	if (!ok) {
		GtkWidget *d = gtk_message_dialog_new(im->win, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "The picture couldn’t be saved.");
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", e ? e->message : "");
		gtk_dialog_run(GTK_DIALOG(d));
		gtk_widget_destroy(d);
		g_clear_error(&e);
		return;
	}
	im->done(im->data, dest);
}

static gboolean changed(ImgMarkup *im) { return im->ops->len || markup_shapes(im->mk)->len; }

static void save_to(ImgMarkup *im, const char *dest)
{
	if (im->saving)
		return;
	SaveJob *j = g_new0(SaveJob, 1);
	j->src = g_strdup(im->path);
	j->dest = g_strdup(dest);
	j->ops = g_array_copy(im->ops);
	j->shapes = markup_save_shapes(im->mk);
	j->full_w = im->full_w;
	j->full_h = im->full_h;
	im->saving = TRUE;
	gtk_widget_queue_draw(im->canvas);
	GTask *t = g_task_new(NULL, NULL, saved, im);
	g_task_set_task_data(t, j, (GDestroyNotify)job_free);
	g_task_run_in_thread(t, save_thread);
	g_object_unref(t);
}

static char *copy_path(const char *path, const char *ext)
{
	g_autofree char *dir = g_path_get_dirname(path), *base = g_path_get_basename(path);
	const char *dot = strrchr(base, '.');
	g_autofree char *stem = dot ? g_strndup(base, dot - base) : g_strdup(base);
	const char *e = ext ? ext : dot ? dot : ".png";
	for (int n = 1; n < 1000; n++) {
		g_autofree char *f = n == 1 ? g_strdup_printf("%s copy%s", stem, e) : g_strdup_printf("%s copy %d%s", stem, n, e);
		char *p = g_build_filename(dir, f, NULL);
		if (!g_file_test(p, G_FILE_TEST_EXISTS))
			return p;
		g_free(p);
	}
	return NULL;
}

static void mk_done(gpointer data)
{
	ImgMarkup *im = data;
	if (!changed(im)) {
		im->done(im->data, NULL);
		return;
	}
	/* Into the file, if it's a kind Pictures can write; else a PNG beside it. */
	if (format_of(im->path)) {
		save_to(im, im->path);
	} else {
		g_autofree char *p = copy_path(im->path, ".png");
		if (p)
			save_to(im, p);
	}
}

static void mk_duplicate(gpointer data)
{
	ImgMarkup *im = data;
	g_autofree char *p = copy_path(im->path, format_of(im->path) ? NULL : ".png");
	if (p)
		save_to(im, p);
}

/* ---- Making one ---- */

static gboolean canvas_key(GtkWidget *wd, GdkEventKey *e, ImgMarkup *im)
{
	(void)wd;
	if ((e->state & (GDK_CONTROL_MASK | GDK_SUPER_MASK | GDK_MOD4_MASK)) && gdk_keyval_to_lower(e->keyval) == GDK_KEY_z) {
		mk_undo(im);
		return TRUE;
	}
	gboolean r = markup_key(im->mk, e);
	if (r)
		markup_set_can_undo(im->mk, !g_queue_is_empty(&im->undo));
	return r;
}

ImgMarkup *imgmarkup_new(GtkWindow *win, const char *path, ImgMarkupDone done, gpointer data, GError **error)
{
	int fw = 0, fh = 0;
	if (!gdk_pixbuf_get_file_info(path, &fw, &fh)) {
		g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "It isn’t a picture Pictures can mark up.");
		return NULL;
	}
	GdkPixbuf *raw = gdk_pixbuf_new_from_file_at_scale(path, PREVIEW_BOX, PREVIEW_BOX, TRUE, error);
	if (!raw)
		return NULL;
	/* The camera's turn: orientations 5 to 8 swap width and height. */
	const char *o = gdk_pixbuf_get_option(raw, "orientation");
	gboolean turned = o && atoi(o) >= 5 && atoi(o) <= 8;
	GdkPixbuf *base = gdk_pixbuf_apply_embedded_orientation(raw);
	g_object_unref(raw);
	ImgMarkup *im = g_new0(ImgMarkup, 1);
	im->win = win;
	im->path = g_strdup(path);
	im->done = done;
	im->data = data;
	im->base = base;
	/* The picture's own size, upright. */
	im->full_w = turned ? fh : fw;
	im->full_h = turned ? fw : fh;
	im->base_k = (double)gdk_pixbuf_get_width(base) / MAX(im->full_w, 1);
	im->ops = g_array_new(FALSE, FALSE, sizeof(Op));
	g_queue_init(&im->undo);
	static const MarkupHooks hooks = {
		.redraw = mk_redraw, .done = mk_done, .duplicate = mk_duplicate, .rotate = mk_rotate, .crop = mk_crop,
		.size = mk_size, .undo = mk_undo, .finished = NULL, .highlight = NULL,
	};
	im->mk = markup_new(win, &hooks, im);
	im->bar = markup_bar(im->mk);
	im->canvas = gtk_drawing_area_new();
	gtk_widget_set_can_focus(im->canvas, TRUE);
	gtk_widget_add_events(im->canvas, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK |
			      GDK_KEY_PRESS_MASK);
	g_signal_connect(im->canvas, "draw", G_CALLBACK(draw_canvas), im);
	g_signal_connect(im->canvas, "button-press-event", G_CALLBACK(canvas_press), im);
	g_signal_connect(im->canvas, "motion-notify-event", G_CALLBACK(canvas_motion), im);
	g_signal_connect(im->canvas, "button-release-event", G_CALLBACK(canvas_release), im);
	g_signal_connect(im->canvas, "key-press-event", G_CALLBACK(canvas_key), im);
	g_object_ref_sink(im->bar);
	g_object_ref_sink(im->canvas);
	refresh_work(im);
	return im;
}

GtkWidget *imgmarkup_bar(ImgMarkup *im) { return im->bar; }
GtkWidget *imgmarkup_canvas(ImgMarkup *im) { return im->canvas; }
Markup *imgmarkup_markup(ImgMarkup *im) { return im->mk; }
gboolean imgmarkup_busy(ImgMarkup *im) { return im->saving; }

void imgmarkup_free(ImgMarkup *im)
{
	if (!im)
		return;
	g_queue_clear_full(&im->undo, (GDestroyNotify)step_free);
	g_clear_pointer(&im->work, cairo_surface_destroy);
	g_object_unref(im->base);
	g_array_unref(im->ops);
	markup_free(im->mk);
	gtk_widget_destroy(im->bar);
	gtk_widget_destroy(im->canvas);
	g_object_unref(im->bar);
	g_object_unref(im->canvas);
	g_free(im->path);
	g_free(im);
}

/* For tests: a shape drawn as the pointer would (in the picture's pixels). */
void imgmarkup_test_drag(ImgMarkup *im, MkTool t, double x0, double y0, double x1, double y1)
{
	markup_set_tool(im->mk, t);
	GPtrArray *snap = markup_save_shapes(im->mk);
	if (markup_press(im->mk, 0, x0, y0, im->k > 0 ? im->k : 1)) {
		Step *s = g_new0(Step, 1);
		s->ops = im->ops->len;
		s->shapes = snap;
		g_queue_push_head(&im->undo, s);
		snap = NULL;
		for (int k = 1; k <= 8; k++)
			markup_drag(im->mk, x0 + (x1 - x0) * k / 8, y0 + (y1 - y0) * k / 8 + (k % 2) * 6);
		markup_release(im->mk, x1, y1);
	}
	if (snap)
		g_ptr_array_unref(snap);
	markup_set_can_undo(im->mk, TRUE);
}

void imgmarkup_test(ImgMarkup *im, const char *what)
{
	if (!strcmp(what, "rotate"))
		mk_rotate(im);
	else if (!strcmp(what, "undo"))
		mk_undo(im);
	else if (!strcmp(what, "done"))
		mk_done(im);
	else if (!strcmp(what, "duplicate"))
		mk_duplicate(im);
	else if (g_str_has_prefix(what, "crop=")) {
		double a, b, c, d;
		if (sscanf(what + 5, "%lf:%lf:%lf:%lf", &a, &b, &c, &d) == 4)
			mk_crop(im, 0, a * im->cur_w, b * im->cur_h, c * im->cur_w, d * im->cur_h);
	} else if (g_str_has_prefix(what, "text=")) {
		/* text=X:Y:words, in the picture's pixels */
		double x, y;
		char words[200] = "";
		if (sscanf(what + 5, "%lf:%lf:%199[^\n]", &x, &y, words) == 3) {
			GPtrArray *now = markup_save_shapes(im->mk);
			checkpoint(im);
			MkShape *t = mk_shape_new(T_TEXT, 0);
			gdk_rgba_parse(&t->colour, "#e03a3e");
			t->width = MAX(14, im->cur_h / 18.0);
			t->x0 = x;
			t->y0 = y;
			t->text = g_strdelimit(g_strdup(words), "_", ' ');
			g_ptr_array_add(now, t);
			markup_restore_shapes(im->mk, now);
			g_ptr_array_unref(now);
		}
	} else if (g_str_has_prefix(what, "size=")) {
		int w = atoi(what + 5);
		Op o = {OP_SIZE, 0, 0, 0, 0, 0, w, (int)round((double)w * im->cur_h / MAX(im->cur_w, 1))};
		add_op(im, o);
	}
}
