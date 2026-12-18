/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Covers: the albums as big covers standing in a row, the one in the middle facing
 * you, the others turned towards it on either side, each with its reflection on a
 * black glass floor; the arrow keys, the scroll wheel, the slider or a click glide
 * between them, and a click on the middle one plays it. Its songs are listed below.
 *
 * The graphics chips of the G4 laptops (GeForce FX, Radeon 9000-9700) have only
 * OpenGL 1.x, and GtkGLArea wants 3.2, so the covers are drawn with GLX straight
 * onto the drawing area's own X window: one 256-pixel texture per cover (a power of
 * two, so plain GL 1.1 textures do; mipmaps made on the CPU), quads in
 * a glFrustum perspective, back to front. When there is no hardware GL (or
 * G4_MUSIC_GL=0) cairo draws the same scene: each turned cover in thin vertical
 * strips, every strip scaled by how far away it is.
 *
 * G4_MUSIC_DEBUG=1 prints the frame rate while the covers move; G4_MUSIC_DEMO=1 glides
 * them once to the last cover and back (a few seconds), for measuring it.
 */
#include "music.h"
#include <gdk/gdkx.h>
#include <GL/gl.h>
#include <GL/glx.h>
#include <math.h>
#include <stdlib.h>
#include <time.h>

#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL 0x813D
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

#define TEX 256
#define MAX_TEX 40          /* 16-bit, with mipmaps: about 7 MB of the chip's 28 */
#define ANGLE 70.0          /* how far the side covers turn, degrees */
#define GAP 0.86            /* from the middle cover's centre to the first side cover's */
#define SPACING 0.25        /* between side covers */
#define DEPTH 1.15          /* how far back the side covers stand */
#define EYE_Y 0.5
#define TOP_Y 1.07          /* what shows at the middle cover's distance: up to here */
#define SPAN_Y 1.44         /* ... and this much below it */
#define NEAR 0.5
#define MIRROR 0.34         /* how far down the reflections fade out */

typedef struct {
	GLuint tex;
	cairo_surface_t *surf, *refl;   /* cairo: the cover, and its reflection (faded, upside down) */
	guint32 *tsurf, *trefl;         /* the same, column by column, for raster() */
	gint64 used;
	gboolean placeholder;
} Tex;

static struct {
	GtkWidget *box, *stage, *area, *title, *artist, *scale, *list, *paned;
	GPtrArray *albums;
	double pos, target, scroll_acc;
	gint64 last_us, last_draw;
	guint tick;
	gboolean gl, scale_lock;
	int demo, demo_passes;          /* passes left, of how many */
	int centre_shown, list_shown;
	Display *dpy;
	GLXContext ctx;
	Window xid;
	XVisualInfo *vi;
	gboolean mipmap;
	GLuint loading_tex;
	GHashTable *tex;               /* album key -> Tex* */
	int loads_left;
	gboolean more_to_load;
	/* frame rate */
	int frames;
	gint64 fps_since;
	double draw_s, load_s, swap_s, cpu_s;
	gboolean debug;
	double last_fps;
} C = {.centre_shown = -1, .list_shown = -1};

static double cpu_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* ---- Where everything is ---- */

typedef struct {
	double D, V, aspect, top, bottom, right;
	int W, H;
} Cam;

static void camera(int W, int H, Cam *c)
{
	c->W = W;
	c->H = H;
	c->aspect = H > 0 ? (double)W / H : 1;
	/* Far enough back to see SPAN_Y high, and at least 3.3 wide. */
	double tanh = tan(15 * G_PI / 180);
	c->D = MAX(SPAN_Y / (2 * tanh), 3.3 / (2 * tanh * c->aspect));
	c->V = 2 * c->D * tanh;
	double hi = TOP_Y, lo = TOP_Y - c->V;
	c->top = NEAR * (hi - EYE_Y) / c->D;
	c->bottom = NEAR * (lo - EYE_Y) / c->D;
	c->right = NEAR * (c->V * c->aspect / 2) / c->D;
}

/* Cover number i's place when the row stands at pos. */
static void place(double d, double *x, double *z, double *angle, double *t)
{
	double a = fabs(d), s = d < 0 ? -1 : 1;
	double k = MIN(a, 1.0);
	k = k * k * (3 - 2 * k);           /* ease into the turn */
	*t = k;
	*angle = -s * k * ANGLE;
	*x = s * (k * GAP + MAX(a - 1, 0) * SPACING);
	*z = -k * DEPTH;
}

typedef struct {
	double sx[4], sy[4], w[4];          /* top-left, top-right, bottom-right, bottom-left */
} Quad;

static void project(const Cam *c, double x, double y, double z, double *sx, double *sy, double *w)
{
	double xe = x, ye = y - EYE_Y, ze = z - c->D;
	double nx = NEAR * xe / -ze, ny = NEAR * ye / -ze;
	double ndx = nx / c->right, ndy = (2 * ny - (c->top + c->bottom)) / (c->top - c->bottom);
	*sx = (ndx + 1) / 2 * c->W;
	*sy = (1 - ndy) / 2 * c->H;
	*w = -ze;
}

static void corners(const Cam *c, double d, gboolean mirrored, Quad *q)
{
	double X, Z, ang, t;
	place(d, &X, &Z, &ang, &t);
	double th = ang * G_PI / 180, co = cos(th), si = sin(th);
	static const double lx[4] = {-0.5, 0.5, 0.5, -0.5}, ly[4] = {1, 1, 0, 0};
	for (int i = 0; i < 4; i++) {
		double y = mirrored ? -ly[i] : ly[i];
		project(c, X + lx[i] * co, y, Z - lx[i] * si, &q->sx[i], &q->sy[i], &q->w[i]);
	}
}

static int visible_each_side(const Cam *c)
{
	double half = (c->V * c->aspect / 2) * (c->D + DEPTH) / c->D;
	int n = (int)ceil((half - GAP) / SPACING) + 2;
	return CLAMP(n, 2, 12);
}

/* Back to front: the farthest from the middle first. */
static int *draw_order(int *count)
{
	int n = C.albums ? C.albums->len : 0;
	Cam c;
	camera(gtk_widget_get_allocated_width(C.area), gtk_widget_get_allocated_height(C.area), &c);
	int side = visible_each_side(&c);
	int lo = MAX(0, (int)floor(C.pos) - side), hi = MIN(n - 1, (int)ceil(C.pos) + side);
	int *o = g_new(int, MAX(1, hi - lo + 1));
	int k = 0;
	int l = lo, r = hi;
	while (l <= r) {
		if (fabs(l - C.pos) >= fabs(r - C.pos))
			o[k++] = l++;
		else
			o[k++] = r--;
	}
	*count = k;
	return o;
}

/* ---- Pictures for covers ---- */

static GdkPixbuf *placeholder_for(Album *a)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, TEX, TEX);
	cairo_t *cr = cairo_create(s);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, TEX, TEX);
	cairo_pattern_add_color_stop_rgb(g, 0, 0.42, 0.44, 0.48);
	cairo_pattern_add_color_stop_rgb(g, 1, 0.20, 0.21, 0.24);
	cairo_set_source(cr, g);
	cairo_paint(cr);
	cairo_pattern_destroy(g);
	cairo_surface_t *note = ui_icon("note", 110, 1, 1, 1);
	cairo_set_source_surface(cr, note, (TEX - 110) / 2.0, 46);
	cairo_paint_with_alpha(cr, 0.55);
	cairo_surface_destroy(note);
	PangoLayout *l = pango_cairo_create_layout(cr);
	PangoFontDescription *d = pango_font_description_from_string("Inter Semi-Bold");
	pango_font_description_set_absolute_size(d, 17 * PANGO_SCALE);
	pango_layout_set_font_description(l, d);
	pango_font_description_free(d);
	pango_layout_set_width(l, (TEX - 28) * PANGO_SCALE);
	pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
	pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	pango_layout_set_height(l, -2);
	pango_layout_set_text(l, a->title, -1);
	cairo_move_to(cr, 14, 176);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.92);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	cairo_destroy(cr);
	GdkPixbuf *p = gdk_pixbuf_get_from_surface(s, 0, 0, TEX, TEX);
	cairo_surface_destroy(s);
	return p;
}

static GdkPixbuf *picture_for(Album *a, gboolean *placeholder)
{
	GdkPixbuf *p = NULL;
	*placeholder = FALSE;
	if (a->cover) {
		p = gdk_pixbuf_new_from_file(a->cover, NULL);
		if (p && (gdk_pixbuf_get_width(p) != TEX || gdk_pixbuf_get_height(p) != TEX)) {
			GdkPixbuf *s = lib_square(p, TEX);
			g_object_unref(p);
			p = s;
		}
	}
	if (!p) {
		p = placeholder_for(a);
		*placeholder = TRUE;
	}
	return p;
}

static void tex_free(Tex *t)
{
	if (t->tex && C.ctx) {
		glXMakeCurrent(C.dpy, C.xid, C.ctx);
		glDeleteTextures(1, &t->tex);
	}
	if (t->surf)
		cairo_surface_destroy(t->surf);
	if (t->refl)
		cairo_surface_destroy(t->refl);
	g_free(t->tsurf);
	g_free(t->trefl);
	g_free(t);
}

static void evict(void)
{
	while (g_hash_table_size(C.tex) > MAX_TEX) {
		GHashTableIter it;
		gpointer k, v, oldest = NULL;
		gint64 when = G_MAXINT64;
		g_hash_table_iter_init(&it, C.tex);
		while (g_hash_table_iter_next(&it, &k, &v))
			if (((Tex *)v)->used < when) {
				when = ((Tex *)v)->used;
				oldest = k;
			}
		if (!oldest)
			break;
		g_hash_table_remove(C.tex, oldest);
	}
}

static void upload_level(GdkPixbuf *p, int level)
{
	int n = gdk_pixbuf_get_n_channels(p), stride = gdk_pixbuf_get_rowstride(p);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / n);
	glTexImage2D(GL_TEXTURE_2D, level, GL_RGB5, gdk_pixbuf_get_width(p), gdk_pixbuf_get_height(p), 0, n == 4 ? GL_RGBA : GL_RGB,
		     GL_UNSIGNED_BYTE, gdk_pixbuf_get_pixels(p));
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
}

/* The smaller copies for covers far off are made here, on the CPU, and only sent:
 * asking the driver for them (GL_GENERATE_MIPMAP) has nv30 draw into tiny swizzled
 * targets, which the GeForce FX can refuse. */
static GLuint gl_upload(GdkPixbuf *p)
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	upload_level(p, 0);
	if (C.mipmap) {
		int level = 0;
		GdkPixbuf *prev = g_object_ref(p);
		while (gdk_pixbuf_get_width(prev) > 8) {
			GdkPixbuf *half = gdk_pixbuf_scale_simple(prev, gdk_pixbuf_get_width(prev) / 2, gdk_pixbuf_get_height(prev) / 2,
								  GDK_INTERP_BILINEAR);
			g_object_unref(prev);
			prev = half;
			upload_level(prev, ++level);
		}
		g_object_unref(prev);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	} else {
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	}
	return t;
}

static cairo_surface_t *surface_from(GdkPixbuf *p)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, TEX, TEX);
	cairo_t *cr = cairo_create(s);
	gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	return s;
}

/* The reflection, made once: the picture's lower part upside down, already faded
 * into the black floor, so it is drawn opaque. */
#define REFL_H ((int)(TEX * MIRROR))
static cairo_surface_t *reflection_from(GdkPixbuf *p)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, TEX, REFL_H);
	cairo_t *cr = cairo_create(s);
	cairo_save(cr);
	cairo_translate(cr, 0, TEX);
	cairo_scale(cr, 1, -1);
	gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
	cairo_paint(cr);
	cairo_restore(cr);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, REFL_H);
	cairo_pattern_add_color_stop_rgba(g, 0, 0, 0, 0, 0.60);
	cairo_pattern_add_color_stop_rgba(g, 1, 0, 0, 0, 1);
	cairo_set_source(cr, g);
	cairo_paint(cr);
	cairo_pattern_destroy(g);
	cairo_destroy(cr);
	return s;
}

/* Column by column: raster() walks down columns, and on a G4 reading across rows
 * would cost a trip to memory for every pixel. */
static guint32 *transposed(cairo_surface_t *s)
{
	cairo_surface_flush(s);
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	int stride = cairo_image_surface_get_stride(s) / 4;
	const guint32 *src = (const guint32 *)cairo_image_surface_get_data(s);
	guint32 *t = g_new(guint32, (gsize)w * h);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			t[(gsize)x * h + y] = src[(gsize)y * stride + x];
	return t;
}

/* The cover's picture, made at most a few a frame (the rest show plain until then). */
static Tex *tex_for(Album *a)
{
	Tex *t = g_hash_table_lookup(C.tex, a->key);
	gboolean stale = t && t->placeholder && a->cover;
	if (t && !stale) {
		t->used = g_get_monotonic_time();
		return t;
	}
	if (C.loads_left <= 0) {
		C.more_to_load = TRUE;
		return t;
	}
	C.loads_left--;
	if (C.debug)
		g_printerr("music: Covers loads “%s”%s\n", a->title, stale ? " (its cover arrived)" : "");
	gint64 t0 = g_get_monotonic_time();
	gboolean ph;
	g_autoptr(GdkPixbuf) p = picture_for(a, &ph);
	t = g_new0(Tex, 1);
	t->placeholder = ph;
	t->used = g_get_monotonic_time();
	if (C.gl) {
		t->tex = gl_upload(p);
	} else {
		t->surf = surface_from(p);
		t->refl = reflection_from(p);
		t->tsurf = transposed(t->surf);
		t->trefl = transposed(t->refl);
	}
	g_hash_table_replace(C.tex, g_strdup(a->key), t);
	evict();
	C.load_s += (g_get_monotonic_time() - t0) / 1e6;
	return t;
}

/* ---- OpenGL ---- */

static void gl_quad(const Cam *c, double d, gboolean mirrored, double shade, double alpha_top, double alpha_bottom)
{
	double X, Z, ang, t;
	place(d, &X, &Z, &ang, &t);
	double th = ang * G_PI / 180, co = cos(th), si = sin(th);
	(void)c; (void)t;
	double xl = X - 0.5 * co, zl = Z + 0.5 * si, xr = X + 0.5 * co, zr = Z - 0.5 * si;
	glBegin(GL_QUADS);
	if (!mirrored) {
		glColor4f(shade, shade, shade, 1);
		glTexCoord2f(0, 0); glVertex3f(xl, 1, zl);
		glTexCoord2f(1, 0); glVertex3f(xr, 1, zr);
		glTexCoord2f(1, 1); glVertex3f(xr, 0, zr);
		glTexCoord2f(0, 1); glVertex3f(xl, 0, zl);
	} else {
		/* Upside down below the floor, fading out. */
		double depth = MIRROR;
		glColor4f(shade, shade, shade, alpha_top);
		glTexCoord2f(0, 1); glVertex3f(xl, 0, zl);
		glTexCoord2f(1, 1); glVertex3f(xr, 0, zr);
		glColor4f(shade, shade, shade, alpha_bottom);
		glTexCoord2f(1, 1 - depth); glVertex3f(xr, -depth, zr);
		glTexCoord2f(0, 1 - depth); glVertex3f(xl, -depth, zl);
	}
	glEnd();
}

static void render_gl(void)
{
	if (!C.ctx || !gtk_widget_get_mapped(C.area))
		return;
	gint64 t0 = g_get_monotonic_time();
	double c0 = cpu_now();
	glXMakeCurrent(C.dpy, C.xid, C.ctx);
	int W = gtk_widget_get_allocated_width(C.area), H = gtk_widget_get_allocated_height(C.area);
	Cam c;
	camera(W, H, &c);
	glViewport(0, 0, W, H);
	/* The backdrop, one quad (no separate clear: every pixel counts on these chips). */
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_BLEND);
	glDisable(GL_DEPTH_TEST);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrtho(0, 1, 0, 1, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glBegin(GL_QUADS);
	glColor3f(0, 0, 0);
	glVertex2f(0, 0);
	glVertex2f(1, 0);
	glColor3f(0.0, 0.0, 0.0);
	glVertex2f(1, 0.45);
	glVertex2f(0, 0.45);
	glVertex2f(0, 0.45);
	glVertex2f(1, 0.45);
	glColor3f(0.17, 0.17, 0.19);
	glVertex2f(1, 1);
	glVertex2f(0, 1);
	glEnd();
	if (C.albums && C.albums->len) {
		glMatrixMode(GL_PROJECTION);
		glLoadIdentity();
		glFrustum(-c.right, c.right, c.bottom, c.top, NEAR, 60);
		glMatrixMode(GL_MODELVIEW);
		glLoadIdentity();
		glTranslatef(0, -EYE_Y, -c.D);
		glEnable(GL_TEXTURE_2D);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		C.loads_left = 3;
		C.more_to_load = FALSE;
		int n;
		g_autofree int *o = draw_order(&n);
		for (int k = 0; k < n; k++) {
			int i = o[k];
			double d = i - C.pos, X, Z, ang, t;
			place(d, &X, &Z, &ang, &t);
			double shade = MAX(0.42, 1 - 0.30 * t - 0.035 * MAX(fabs(d) - 1, 0));
			Tex *tx = tex_for(C.albums->pdata[i]);
			glBindTexture(GL_TEXTURE_2D, tx ? tx->tex : C.loading_tex);
			glEnable(GL_BLEND);
			gl_quad(&c, d, TRUE, shade, 0.40, 0);
			glDisable(GL_BLEND);
			gl_quad(&c, d, FALSE, shade, 1, 1);
		}
	}
	gint64 t1 = g_get_monotonic_time();
	glXSwapBuffers(C.dpy, C.xid);
	gint64 t2 = g_get_monotonic_time();
	C.swap_s += (t2 - t1) / 1e6;
	C.draw_s += (t2 - t0) / 1e6;
	C.cpu_s += cpu_now() - c0;
}

static gboolean software_renderer(const char *r)
{
	if (!r)
		return TRUE;
	g_autofree char *low = g_ascii_strdown(r, -1);
	return strstr(low, "llvmpipe") || strstr(low, "softpipe") || strstr(low, "software") || strstr(low, "swrast");
}

static void use_cairo(void);

static gboolean switch_to_cairo(gpointer u)
{
	(void)u;
	use_cairo();
	return G_SOURCE_REMOVE;
}

static void on_gl_realize(GtkWidget *w, gpointer u)
{
	(void)u;
	GdkWindow *gw = gtk_widget_get_window(w);
	if (!gdk_window_ensure_native(gw)) {
		g_idle_add(switch_to_cairo, NULL);
		return;
	}
	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	gdk_window_set_background_pattern(gw, NULL);
	G_GNUC_END_IGNORE_DEPRECATIONS
	C.xid = gdk_x11_window_get_xid(gw);
	C.ctx = glXCreateContext(C.dpy, C.vi, NULL, True);
	if (!C.ctx || !glXMakeCurrent(C.dpy, C.xid, C.ctx)) {
		g_printerr("music: no OpenGL context for Covers; drawing them with cairo\n");
		if (C.ctx)
			glXDestroyContext(C.dpy, C.ctx);
		C.ctx = NULL;
		g_idle_add(switch_to_cairo, NULL);
		return;
	}
	const char *renderer = (const char *)glGetString(GL_RENDERER);
	const char *version = (const char *)glGetString(GL_VERSION);
	const char *ext = (const char *)glGetString(GL_EXTENSIONS);
	if (C.debug)
		g_printerr("music: Covers on %s, OpenGL %s\n", renderer ? renderer : "?", version ? version : "?");
	if (software_renderer(renderer) && !g_getenv("G4_MUSIC_SOFTWARE_GL")) {
		g_printerr("music: OpenGL is %s (no hardware): drawing Covers with cairo\n", renderer ? renderer : "missing");
		glXMakeCurrent(C.dpy, None, NULL);
		glXDestroyContext(C.dpy, C.ctx);
		C.ctx = NULL;
		g_idle_add(switch_to_cairo, NULL);
		return;
	}
	int major = 1, minor = 0;
	if (version)
		sscanf(version, "%d.%d", &major, &minor);
	C.mipmap = major > 1 || minor >= 2;     /* (GL_TEXTURE_MAX_LEVEL) */
	(void)ext;
	/* In step with the screen, if the driver can. */
	const char *glx = glXQueryExtensionsString(C.dpy, DefaultScreen(C.dpy));
	if (glx && strstr(glx, "GLX_MESA_swap_control")) {
		int (*interval)(unsigned) = (int (*)(unsigned))glXGetProcAddress((const GLubyte *)"glXSwapIntervalMESA");
		if (interval)
			interval(1);
	}
	glGenTextures(1, &C.loading_tex);
	glBindTexture(GL_TEXTURE_2D, C.loading_tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	static const unsigned char grey[4 * 3] = {70, 72, 78, 70, 72, 78, 70, 72, 78, 70, 72, 78};
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, grey);
}

static void on_gl_unrealize(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	if (!C.ctx)
		return;
	glXMakeCurrent(C.dpy, C.xid, C.ctx);
	g_hash_table_remove_all(C.tex);
	glDeleteTextures(1, &C.loading_tex);
	C.loading_tex = 0;
	glXMakeCurrent(C.dpy, None, NULL);
	glXDestroyContext(C.dpy, C.ctx);
	C.ctx = NULL;
	C.xid = 0;
}

static gboolean on_gl_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)cr; (void)u;
	render_gl();
	if (C.more_to_load && !C.tick)
		gtk_widget_queue_draw(C.area);
	return TRUE;
}

/* A visual that OpenGL can draw on, double-buffered: the screen's own if it can. */
static GdkVisual *gl_visual(void)
{
	GdkDisplay *gd = gdk_display_get_default();
	if (!GDK_IS_X11_DISPLAY(gd))
		return NULL;
	C.dpy = gdk_x11_display_get_xdisplay(gd);
	int eb, ev;
	if (!glXQueryExtension(C.dpy, &eb, &ev))
		return NULL;
	GdkScreen *screen = gdk_screen_get_default();
	GdkVisual *sys = gdk_screen_get_system_visual(screen);
	XVisualInfo tmpl = {.visualid = XVisualIDFromVisual(gdk_x11_visual_get_xvisual(sys)), .screen = DefaultScreen(C.dpy)};
	int n = 0;
	XVisualInfo *vi = XGetVisualInfo(C.dpy, VisualIDMask | VisualScreenMask, &tmpl, &n);
	int gl = 0, db = 0, rgba = 0;
	if (vi && n > 0) {
		glXGetConfig(C.dpy, vi, GLX_USE_GL, &gl);
		glXGetConfig(C.dpy, vi, GLX_DOUBLEBUFFER, &db);
		glXGetConfig(C.dpy, vi, GLX_RGBA, &rgba);
	}
	if (vi && gl && db && rgba) {
		C.vi = vi;
		return sys;
	}
	if (vi)
		XFree(vi);
	int attrs[] = {GLX_RGBA, GLX_DOUBLEBUFFER, GLX_RED_SIZE, 5, GLX_GREEN_SIZE, 5, GLX_BLUE_SIZE, 5, None};
	vi = glXChooseVisual(C.dpy, DefaultScreen(C.dpy), attrs);
	if (!vi)
		return NULL;
	GdkVisual *v = gdk_x11_screen_lookup_visual(screen, vi->visualid);
	if (!v) {
		XFree(vi);
		return NULL;
	}
	C.vi = vi;
	return v;
}

/* ---- cairo ---- */

/* A turned picture, in thin vertical strips: each strip is the picture's columns
 * for that bit of screen (perspective-correct), scaled to the height there. */
static void strips(cairo_t *cr, cairo_surface_t *s, int sw, int sh, const Quad *q, int step, gboolean smooth)
{
	double xl = q->sx[0], xr = q->sx[1];
	double wl = q->w[0], wr = q->w[1];
	double ytl = q->sy[0], ytr = q->sy[1], ybr = q->sy[2], ybl = q->sy[3];
	if (xr - xl < 1)
		return;
	cairo_pattern_t *pat = cairo_pattern_create_for_surface(s);
	cairo_pattern_set_extend(pat, CAIRO_EXTEND_PAD);
	cairo_matrix_t m;
	if (fabs(ytl - ytr) < 0.5 && fabs(ybl - ybr) < 0.5) {
		/* Facing: one picture, scaled. */
		cairo_pattern_set_filter(pat, smooth ? CAIRO_FILTER_GOOD : CAIRO_FILTER_FAST);
		xl = round(xl), xr = round(xr), ytl = round(ytl), ybl = round(ybl);
		double sx = sw / (xr - xl), sy = sh / (ybl - ytl);
		cairo_matrix_init(&m, sx, 0, 0, sy, -sx * xl, -sy * ytl);
		cairo_pattern_set_matrix(pat, &m);
		cairo_set_source(cr, pat);
		cairo_rectangle(cr, xl, MIN(ytl, ybl), xr - xl, fabs(ybl - ytl));
		cairo_fill(cr);
		cairo_pattern_destroy(pat);
		return;
	}
	cairo_pattern_set_filter(pat, CAIRO_FILTER_FAST);
	cairo_set_source(cr, pat);
	for (double x = floor(xl); x < xr; x += step) {
		double x0 = MAX(x, xl), x1 = MIN(x + step, xr);
		double s0 = (x0 - xl) / (xr - xl), s1 = (x1 - xl) / (xr - xl), sm = (s0 + s1) / 2;
		double u0 = (s0 / wr) / ((1 - s0) / wl + s0 / wr), u1 = (s1 / wr) / ((1 - s1) / wl + s1 / wr);
		/* Whole pixels: pixman's quick scaled copy, no edge mask. */
		double top = round(ytl + sm * (ytr - ytl)), bot = round(ybl + sm * (ybr - ybl));
		double px0 = round(x0), px1 = round(x1);
		if (u1 - u0 < 1e-4 || fabs(bot - top) < 1 || px1 <= px0)
			continue;
		double sx = (u1 - u0) * sw / (px1 - px0), sy = sh / (bot - top);
		cairo_matrix_init(&m, sx, 0, 0, sy, u0 * sw - sx * px0, -sy * top);
		cairo_pattern_set_matrix(pat, &m);
		cairo_rectangle(cr, px0, MIN(top, bot), px1 - px0, fabs(bot - top));
		cairo_fill(cr);
	}
	cairo_pattern_destroy(pat);
}

static void quad_path(cairo_t *cr, const Quad *q)
{
	cairo_move_to(cr, q->sx[0], q->sy[0]);
	for (int i = 1; i < 4; i++)
		cairo_line_to(cr, q->sx[i], q->sy[i]);
	cairo_close_path(cr);
}

/* A cover's corners between two heights (1 and 0 for the cover, 0 and -MIRROR for
 * its reflection), in the order strips() wants: the picture's top row first. */
static void corners_between(const Cam *c, double d, double ytop, double ybot, Quad *q)
{
	double X, Z, ang, t;
	place(d, &X, &Z, &ang, &t);
	double th = ang * G_PI / 180, co = cos(th), si = sin(th);
	static const double lx[4] = {-0.5, 0.5, 0.5, -0.5};
	for (int i = 0; i < 4; i++)
		project(c, X + lx[i] * co, i < 2 ? ytop : ybot, Z - lx[i] * si, &q->sx[i], &q->sy[i], &q->w[i]);
}

/* A cover (or its reflection) turned in perspective, drawn straight into the
 * frame's pixels: down each screen column, the picture's column for it
 * (perspective-correct) stretched to the height there, darkened by shade. Far
 * cheaper on a G4 than hundreds of small scaled cairo fills. Both are cairo RGB24
 * pixels: 32-bit words, whatever the byte order. */
static void raster(guint32 *dst, int dstride, int W, int H, const guint32 *src, int sw, int sh, const Quad *q, double shade)
{
	double xl = q->sx[0], xr = q->sx[1], wl = q->w[0], wr = q->w[1];
	double ytl = q->sy[0], ytr = q->sy[1], ybr = q->sy[2], ybl = q->sy[3];
	if (xr - xl < 0.5)
		return;
	guint32 k = (guint32)CLAMP(shade * 256, 0, 256);
	int xa = MAX(0, (int)floor(xl)), xb = MIN(W, (int)ceil(xr));
	for (int x = xa; x < xb; x++) {
		double xc = x + 0.5;
		if (xc < xl || xc >= xr)
			continue;
		double f = (xc - xl) / (xr - xl);
		double u = (f / wr) / ((1 - f) / wl + f / wr);
		int ui = CLAMP((int)(u * sw), 0, sw - 1);
		double top = ytl + f * (ytr - ytl), bot = ybl + f * (ybr - ybl);
		int y0 = MAX(0, (int)ceil(top - 0.5)), y1 = MIN(H, (int)ceil(bot - 0.5));
		if (y1 <= y0)
			continue;
		double dv = sh / (bot - top);
		gint32 vf = (gint32)(((y0 + 0.5) - top) * dv * 65536), dvf = (gint32)(dv * 65536);
		const guint32 *col = src + (gsize)ui * sh;      /* (column-major) */
		guint32 *d = dst + (gsize)y0 * dstride + x;
		for (int y = y0; y < y1; y++, d += dstride, vf += dvf) {
			int vi = vf >> 16;
			guint32 p = col[CLAMP(vi, 0, sh - 1)];
			if (k < 256)
				p = ((((p & 0xff00ff) * k) >> 8) & 0xff00ff) | ((((p & 0x00ff00) * k) >> 8) & 0x00ff00);
			*d = p;
		}
	}
}

/* Drawn in our own memory, then put on the screen in one piece. */
static cairo_surface_t *frame, *backdrop;

static gboolean on_cairo_draw(GtkWidget *w, cairo_t *wcr, gpointer u)
{
	(void)u;
	gint64 t0 = g_get_monotonic_time();
	double c0 = cpu_now();
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	if (W < 2 || H < 2)
		return TRUE;
	if (!frame || cairo_image_surface_get_width(frame) != W || cairo_image_surface_get_height(frame) != H) {
		if (frame)
			cairo_surface_destroy(frame);
		if (backdrop)
			cairo_surface_destroy(backdrop);
		/* The window's own kind of image (shared memory with the X server, when it
		 * can), so putting it on the screen copies as little as possible. */
		frame = gdk_window_create_similar_image_surface(gtk_widget_get_window(w), CAIRO_FORMAT_RGB24, W, H, 1);
		if (!frame || cairo_surface_get_type(frame) != CAIRO_SURFACE_TYPE_IMAGE) {
			if (frame)
				cairo_surface_destroy(frame);
			frame = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
		}
		backdrop = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
		cairo_t *b = cairo_create(backdrop);
		cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, H);
		cairo_pattern_add_color_stop_rgb(g, 0, 0.17, 0.17, 0.19);
		cairo_pattern_add_color_stop_rgb(g, 0.55, 0, 0, 0);
		cairo_set_source(b, g);
		cairo_paint(b);
		cairo_pattern_destroy(g);
		cairo_destroy(b);
	}
	cairo_t *cr = cairo_create(frame);
	cairo_set_source_surface(cr, backdrop, 0, 0);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_paint(cr);
	cairo_surface_flush(frame);
	guint32 *px = (guint32 *)cairo_image_surface_get_data(frame);
	int stride = cairo_image_surface_get_stride(frame) / 4;
	Cam c;
	camera(W, H, &c);
	gboolean moving = C.tick != 0;
	C.loads_left = 3;
	C.more_to_load = FALSE;
	int n = 0;
	g_autofree int *o = C.albums && C.albums->len ? draw_order(&n) : NULL;
	Tex *still = NULL;
	Quad still_q = {{0}, {0}, {0}};
	for (int k = 0; k < n; k++) {
		int i = o[k];
		double d = i - C.pos, X, Z, ang, t;
		place(d, &X, &Z, &ang, &t);
		double shade = MAX(0.42, 1 - 0.30 * t - 0.035 * MAX(fabs(d) - 1, 0));
		Tex *tx = tex_for(C.albums->pdata[i]);
		Quad q, r;
		corners_between(&c, d, 1, 0, &q);
		corners_between(&c, d, 0, -MIRROR, &r);
		if (!tx || !tx->surf) {
			cairo_surface_mark_dirty(frame);
			quad_path(cr, &q);
			cairo_set_source_rgb(cr, 0.27, 0.28, 0.31);
			cairo_fill(cr);
			cairo_surface_flush(frame);
			continue;
		}
		raster(px, stride, W, H, tx->trefl, TEX, REFL_H, &r, shade);
		/* The middle one, standing still, smoothly scaled by cairo (last: it's in front). */
		if (!moving && fabs(d) < 0.001) {
			still = tx;
			still_q = q;
			continue;
		}
		raster(px, stride, W, H, tx->tsurf, TEX, TEX, &q, shade);
	}
	cairo_surface_mark_dirty(frame);
	if (still) {
		cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
		strips(cr, still->surf, TEX, TEX, &still_q, 2, TRUE);
	}
	cairo_destroy(cr);
	gint64 t1 = g_get_monotonic_time();
	cairo_set_source_surface(wcr, frame, 0, 0);
	cairo_set_operator(wcr, CAIRO_OPERATOR_SOURCE);
	cairo_paint(wcr);
	gint64 t2 = g_get_monotonic_time();
	C.swap_s += (t2 - t1) / 1e6;
	C.draw_s += (t2 - t0) / 1e6;
	C.cpu_s += cpu_now() - c0;
	if (C.more_to_load && !C.tick)
		gtk_widget_queue_draw(w);
	return TRUE;
}

/* ---- Moving ---- */

static void show_centre(gboolean settled);

static void count_frame(void)
{
	if (!C.debug)
		return;
	gint64 now = g_get_monotonic_time();
	if (!C.fps_since)
		C.fps_since = now;
	C.frames++;
	if (now - C.fps_since >= 2000000) {
		double secs = (now - C.fps_since) / 1e6;
		C.last_fps = C.frames / secs;
		g_printerr("music: Covers (%s) %.1f frames a second, drawing %.1f ms a frame (our CPU %.1f ms, loading %.1f,"
			   " putting on screen %.1f)\n", C.gl ? "OpenGL" : "cairo", C.last_fps, 1000 * C.draw_s / MAX(1, C.frames),
			   1000 * C.cpu_s / MAX(1, C.frames), 1000 * C.load_s / MAX(1, C.frames), 1000 * C.swap_s / MAX(1, C.frames));
		C.frames = 0;
		C.draw_s = C.load_s = C.swap_s = C.cpu_s = 0;
		C.fps_since = now;
	}
}

static gboolean on_tick(GtkWidget *w, GdkFrameClock *fc, gpointer u)
{
	(void)w; (void)u;
	gint64 now = gdk_frame_clock_get_frame_time(fc);
	double dt = C.last_us ? (now - C.last_us) / 1e6 : 1 / 60.0;
	C.last_us = now;
	dt = CLAMP(dt, 0.001, 0.1);
	/* The demo: to the last cover and back to the first, once, then still; it
	 * starts once the covers in view are loaded. */
	if (C.demo == C.demo_passes && C.more_to_load) {
		C.frames = 0;
		C.fps_since = 0;
		C.draw_s = C.load_s = C.swap_s = 0;
	} else if (C.demo && fabs(C.target - C.pos) < 0.05 && C.albums && C.albums->len > 1) {
		C.target = (C.demo_passes - C.demo) % 2 == 0 ? C.albums->len - 1 : 0;
		C.demo--;
	}
	double gap = C.target - C.pos;
	double step = gap * (1 - exp(-dt * 8.5));
	/* Never slower than a cover in a quarter second, near the end. */
	double least = dt * 2.2;
	if (fabs(step) < least)
		step = fabs(gap) < least ? gap : copysign(least, gap);
	C.pos += step;
	gboolean done = fabs(C.target - C.pos) < 0.0005 && !C.demo;
	if (done)
		C.pos = C.target;
	/* About 30 frames a second is plenty, and spares the chip and the compositor. */
	if (done || now - C.last_draw >= 30000) {
		C.last_draw = now;
		if (C.gl)
			render_gl();
		else
			gtk_widget_queue_draw(C.area);
		count_frame();
	}
	show_centre(done);
	if (done && !C.more_to_load) {
		if (C.debug && C.frames > 1) {
			double secs = (g_get_monotonic_time() - C.fps_since) / 1e6;
			g_printerr("music: Covers (%s) glide: %d frames in %.2f s, %.1f a second, drawing %.1f ms a frame"
				   " (of which loading covers %.1f, swapping %.1f)\n",
				   C.gl ? "OpenGL" : "cairo", C.frames, secs, C.frames / MAX(secs, 0.001), 1000 * C.draw_s / C.frames,
				   1000 * C.load_s / C.frames, 1000 * C.swap_s / C.frames);
		}
		C.tick = 0;
		C.last_us = 0;
		C.fps_since = 0;
		C.frames = 0;
		C.draw_s = C.load_s = C.swap_s = C.cpu_s = 0;
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

static void go_to(double target)
{
	if (!C.albums || !C.albums->len)
		return;
	C.target = CLAMP(round(target), 0, C.albums->len - 1);
	if (!C.tick && C.area)
		C.tick = gtk_widget_add_tick_callback(C.area, on_tick, NULL, NULL);
}

static void show_centre(gboolean settled)
{
	if (!C.albums || !C.albums->len) {
		gtk_label_set_text(GTK_LABEL(C.title), "");
		gtk_label_set_text(GTK_LABEL(C.artist), "");
		songs_view_set(C.list, NULL);
		C.centre_shown = C.list_shown = -1;
		return;
	}
	int i = CLAMP((int)round(C.pos), 0, (int)C.albums->len - 1);
	Album *a = C.albums->pdata[i];
	if (i != C.centre_shown) {
		C.centre_shown = i;
		gtk_label_set_text(GTK_LABEL(C.title), a->title);
		gtk_label_set_text(GTK_LABEL(C.artist), a->artist);
		C.scale_lock = TRUE;
		gtk_range_set_value(GTK_RANGE(C.scale), i);
		C.scale_lock = FALSE;
	}
	if (settled && i != C.list_shown) {
		C.list_shown = i;
		songs_view_set(C.list, a->tracks);
	}
}

static void on_scale(GtkRange *r, gpointer u)
{
	(void)u;
	if (!C.scale_lock)
		go_to(gtk_range_get_value(r));
}

static int hit(double x, double y)
{
	if (!C.albums || !C.albums->len)
		return -1;
	Cam c;
	camera(gtk_widget_get_allocated_width(C.area), gtk_widget_get_allocated_height(C.area), &c);
	int n;
	g_autofree int *o = draw_order(&n);
	for (int k = n - 1; k >= 0; k--) {          /* front to back */
		Quad q;
		corners(&c, o[k] - C.pos, FALSE, &q);
		gboolean in = TRUE;
		for (int e = 0; e < 4 && in; e++) {
			int f = (e + 1) % 4;
			double cross = (q.sx[f] - q.sx[e]) * (y - q.sy[e]) - (q.sy[f] - q.sy[e]) * (x - q.sx[e]);
			in = cross >= 0;
		}
		if (in)
			return o[k];
	}
	return -1;
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	gtk_widget_grab_focus(C.area);
	if (e->button != 1 || e->type != GDK_BUTTON_PRESS)
		return TRUE;
	int i = hit(e->x, e->y);
	if (i < 0)
		return TRUE;
	if (i == (int)round(C.target) && fabs(C.target - C.pos) < 0.3)
		ui_play_album(C.albums->pdata[i], 0);
	else
		go_to(i);
	return TRUE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, gpointer u)
{
	(void)w; (void)u;
	double dx = 0, dy = 0;
	switch (e->direction) {
	case GDK_SCROLL_UP: case GDK_SCROLL_LEFT: go_to(C.target - 1); break;
	case GDK_SCROLL_DOWN: case GDK_SCROLL_RIGHT: go_to(C.target + 1); break;
	case GDK_SCROLL_SMOOTH:
		gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
		C.scroll_acc += dx + dy;
		while (C.scroll_acc >= 1) {
			go_to(C.target + 1);
			C.scroll_acc -= 1;
		}
		while (C.scroll_acc <= -1) {
			go_to(C.target - 1);
			C.scroll_acc += 1;
		}
		break;
	}
	return TRUE;
}

gboolean covers_key(GtkWidget *cv, GdkEventKey *e)
{
	(void)cv;
	if (!C.albums || !C.albums->len)
		return FALSE;
	switch (e->keyval) {
	case GDK_KEY_Left: case GDK_KEY_KP_Left: go_to(C.target - 1); return TRUE;
	case GDK_KEY_Right: case GDK_KEY_KP_Right: go_to(C.target + 1); return TRUE;
	case GDK_KEY_Page_Up: go_to(C.target - 8); return TRUE;
	case GDK_KEY_Page_Down: go_to(C.target + 8); return TRUE;
	case GDK_KEY_Home: go_to(0); return TRUE;
	case GDK_KEY_End: go_to(C.albums->len - 1); return TRUE;
	case GDK_KEY_Return: case GDK_KEY_KP_Enter:
		if (!gtk_widget_has_focus(C.list)) {
			ui_play_album(C.albums->pdata[(int)round(C.target)], 0);
			return TRUE;
		}
		return FALSE;
	default:
		return FALSE;
	}
}

static void on_area_size(GtkWidget *w, GdkRectangle *r, gpointer u)
{
	(void)w; (void)r; (void)u;
	if (C.gl)
		gtk_widget_queue_draw(C.area);
}

static void tex_table(void)
{
	if (C.tex)
		g_hash_table_unref(C.tex);
	C.tex = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)tex_free);
}

static GtkWidget *area_new(gboolean gl)
{
	GtkWidget *a = gtk_drawing_area_new();
	gtk_widget_set_can_focus(a, TRUE);
	gtk_widget_set_hexpand(a, TRUE);
	gtk_widget_set_vexpand(a, TRUE);
	gtk_widget_set_size_request(a, 300, 160);
	gtk_widget_add_events(a, GDK_BUTTON_PRESS_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(a, "button-press-event", G_CALLBACK(on_press), NULL);
	g_signal_connect(a, "scroll-event", G_CALLBACK(on_scroll), NULL);
	g_signal_connect(a, "size-allocate", G_CALLBACK(on_area_size), NULL);
	if (gl) {
		GdkVisual *v = gl_visual();
		if (!v)
			return area_new(FALSE);
		gtk_widget_set_visual(a, v);
		gtk_widget_set_app_paintable(a, TRUE);
		G_GNUC_BEGIN_IGNORE_DEPRECATIONS
		gtk_widget_set_double_buffered(a, FALSE);
		G_GNUC_END_IGNORE_DEPRECATIONS
		g_signal_connect(a, "realize", G_CALLBACK(on_gl_realize), NULL);
		g_signal_connect(a, "unrealize", G_CALLBACK(on_gl_unrealize), NULL);
		g_signal_connect(a, "draw", G_CALLBACK(on_gl_draw), NULL);
		C.gl = TRUE;
	} else {
		g_signal_connect(a, "draw", G_CALLBACK(on_cairo_draw), NULL);
		C.gl = FALSE;
	}
	return a;
}

static void use_cairo(void)
{
	if (!C.gl)
		return;
	if (C.tick) {
		gtk_widget_remove_tick_callback(C.area, C.tick);
		C.tick = 0;
	}
	gtk_widget_destroy(C.area);
	tex_table();
	C.area = area_new(FALSE);
	gtk_box_pack_start(GTK_BOX(C.stage), C.area, TRUE, TRUE, 0);
	gtk_box_reorder_child(GTK_BOX(C.stage), C.area, 0);
	gtk_widget_show(C.area);
}

/* ---- Outside ---- */

GtkWidget *covers_new(void)
{
	C.debug = g_getenv("G4_MUSIC_DEBUG") != NULL;
	/* G4_MUSIC_DEMO=N: N glides (2 when not a number), 12 at most. */
	C.demo = g_getenv("G4_MUSIC_DEMO") ? CLAMP(atoi(g_getenv("G4_MUSIC_DEMO")), 0, 12) : 0;
	if (g_getenv("G4_MUSIC_DEMO") && C.demo < 2)
		C.demo = 2;
	C.demo_passes = C.demo;
	tex_table();
	C.paned = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
	gtk_style_context_add_class(gtk_widget_get_style_context(C.paned), "covers");
	C.stage = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(C.stage), "covers-stage");
	const char *want = g_getenv("G4_MUSIC_GL");
	C.area = area_new(!want || strcmp(want, "0"));
	gtk_box_pack_start(GTK_BOX(C.stage), C.area, TRUE, TRUE, 0);
	C.title = gtk_label_new("");
	C.artist = gtk_label_new("");
	gtk_style_context_add_class(gtk_widget_get_style_context(C.title), "covers-title");
	gtk_style_context_add_class(gtk_widget_get_style_context(C.artist), "covers-artist");
	gtk_label_set_ellipsize(GTK_LABEL(C.title), PANGO_ELLIPSIZE_END);
	gtk_label_set_ellipsize(GTK_LABEL(C.artist), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(C.stage), C.title, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(C.stage), C.artist, FALSE, FALSE, 0);
	C.scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 1);
	gtk_scale_set_draw_value(GTK_SCALE(C.scale), FALSE);
	gtk_widget_set_margin_start(C.scale, 120);
	gtk_widget_set_margin_end(C.scale, 120);
	gtk_widget_set_margin_top(C.scale, 6);
	gtk_widget_set_margin_bottom(C.scale, 10);
	gtk_widget_set_can_focus(C.scale, FALSE);
	g_signal_connect(C.scale, "value-changed", G_CALLBACK(on_scale), NULL);
	gtk_box_pack_start(GTK_BOX(C.stage), C.scale, FALSE, FALSE, 0);
	C.list = songs_view_new(FALSE);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(sw), C.list);
	gtk_paned_pack1(GTK_PANED(C.paned), C.stage, TRUE, FALSE);
	gtk_paned_pack2(GTK_PANED(C.paned), sw, FALSE, TRUE);
	gtk_paned_set_position(GTK_PANED(C.paned), 330);
	gtk_widget_set_size_request(sw, -1, 90);
	return C.paned;
}

GtkWidget *covers_song_list(GtkWidget *cv)
{
	(void)cv;
	return C.list;
}

void covers_set(GtkWidget *cv, GPtrArray *albums)
{
	(void)cv;
	const char *was = NULL;
	if (C.albums && C.albums->len && C.centre_shown >= 0 && C.centre_shown < (int)C.albums->len)
		was = g_strdup(((Album *)C.albums->pdata[C.centre_shown])->key);
	if (C.albums)
		g_ptr_array_unref(C.albums);
	C.albums = g_ptr_array_new();
	for (guint i = 0; albums && i < albums->len; i++)
		g_ptr_array_add(C.albums, albums->pdata[i]);
	int at = 0;
	for (guint i = 0; was && i < C.albums->len; i++)
		if (!strcmp(((Album *)C.albums->pdata[i])->key, was))
			at = i;
	g_free((char *)was);
	/* G4_MUSIC_COVERS_START=N: open at the Nth album (for screenshots). */
	static gboolean started;
	if (!started && g_getenv("G4_MUSIC_COVERS_START") && C.albums->len) {
		started = TRUE;
		at = CLAMP(atoi(g_getenv("G4_MUSIC_COVERS_START")), 0, (int)C.albums->len - 1);
	}
	C.pos = C.target = at;
	C.centre_shown = C.list_shown = -1;
	C.scale_lock = TRUE;
	gtk_range_set_range(GTK_RANGE(C.scale), 0, MAX(1, (int)C.albums->len - 1));
	gtk_widget_set_sensitive(C.scale, C.albums->len > 1);
	C.scale_lock = FALSE;
	show_centre(TRUE);
	gtk_widget_queue_draw(C.area);
	if (C.demo)
		go_to(C.target);
}

void covers_cover_changed(GtkWidget *cv, Album *a)
{
	(void)cv;
	if (C.tex)
		g_hash_table_remove(C.tex, a->key);
	if (C.area)
		gtk_widget_queue_draw(C.area);
}

void covers_show_album(GtkWidget *cv, Album *a)
{
	(void)cv;
	for (guint i = 0; C.albums && i < C.albums->len; i++)
		if (C.albums->pdata[i] == a) {
			go_to(i);
			return;
		}
}

Album *covers_centre(GtkWidget *cv)
{
	(void)cv;
	if (!C.albums || !C.albums->len)
		return NULL;
	return C.albums->pdata[CLAMP((int)round(C.target), 0, (int)C.albums->len - 1)];
}
