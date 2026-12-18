/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Displays: each screen's size and refresh rate (XRandR), an external screen mirrored
 * or beside the built-in one and where, the built-in screen's brightness, and the
 * night tint.
 *
 * A change of size asks, as the Mac does, whether to keep it, and goes back by itself
 * after 15 seconds if no one can see to answer. What's kept is saved for this set of
 * screens in ~/.config/g4linux/displays, and g4-settingsd puts it back at each login
 * and whenever those screens are connected again (apply.c).
 *
 * The brightness is the kernel's backlight (/sys/class/backlight), set through
 * elogind (Session.SetBrightness: no password, for the person at the Mac), or the
 * helper where elogind can't. */
#define _GNU_SOURCE
#include "settings.h"
#include "apply.h"

#include <gdk/gdkx.h>
#include <X11/Xatom.h>
#include <math.h>
#include <string.h>
#include <unistd.h>

typedef struct {
	char name[32];          /* LVDS-1 */
	char label[64];         /* "Built-in Display", or the screen's own name */
	gboolean builtin;
	GArray *sizes;          /* distinct sizes it can show (int pairs), biggest first */
	int pref_w, pref_h;     /* its preferred */
} ScreenInfo;

static Display *dpy;
static ScreenInfo screens[8];
static int n_screens, selected;
static ScreenLayout cur;
static GtkWidget *arrange_group, *arrange, *mirror_check, *which_combo, *size_combo, *rate_combo;
static GtkWidget *bright_group, *bright_scale, *tint_combo, *tint_scale, *tint_hours, *from_combo, *to_combo;
static GtkWidget *page_box, *hours_row;
static cairo_surface_t *wall_thumb;
static guint bright_timer, bright_poll;
static char *backlight;                 /* its name in /sys/class/backlight */
static int bright_max;
static gboolean filling;                /* setting the controls from X: not a person's choice */

/* ---- What X has ---- */

static const char *connector_label(const char *name)
{
	if (g_str_has_prefix(name, "VGA"))
		return "VGA Display";
	if (g_str_has_prefix(name, "DVI"))
		return "DVI Display";
	if (g_str_has_prefix(name, "HDMI"))
		return "HDMI Display";
	if (g_str_has_prefix(name, "DP") || g_str_has_prefix(name, "DisplayPort"))
		return "DisplayPort Display";
	if (g_str_has_prefix(name, "TV") || g_str_has_prefix(name, "S-video") || g_str_has_prefix(name, "Composite"))
		return "TV";
	return NULL;
}

/* The screen's own name, from its EDID (a descriptor tagged 0xFC). */
static gboolean edid_name(RROutput out, char *buf, size_t size)
{
	Atom edid = XInternAtom(dpy, "EDID", True);
	if (!edid)
		return FALSE;
	unsigned char *data = NULL;
	Atom type;
	int format;
	unsigned long n = 0, left;
	gboolean found = FALSE;
	if (XRRGetOutputProperty(dpy, out, edid, 0, 64, False, False, AnyPropertyType, &type, &format, &n, &left, &data) ==
		    Success && data && format == 8 && n >= 128) {
		for (int d = 54; d <= 108 && !found; d += 18) {
			const unsigned char *p = data + d;
			if (p[0] || p[1] || p[2] || p[3] != 0xfc)
				continue;
			size_t k = 0;
			for (int i = 5; i < 18 && p[i] != 0x0a && k + 1 < size; i++)
				if (p[i] >= 0x20 && p[i] < 0x7f)
					buf[k++] = (char)p[i];
			buf[k] = 0;
			g_strstrip(buf);
			found = *buf != 0;
		}
	}
	if (data)
		XFree(data);
	return found;
}

static int by_area(gconstpointer a, gconstpointer b)
{
	const int *x = a, *y = b;
	return y[0] * y[1] - x[0] * x[1];
}

/* An all-in-one Mac's own screen, whose connector doesn't say it's built in as a laptop's
 * LVDS does: the iMac G4's flat panel, on its digital output (DVI), and the eMac's tube,
 * on its first VGA. The kind of Mac from Open Firmware's model and models.txt. */
static const char *allinone_panel(void)
{
	static const char *prefix;
	static gboolean read;
	if (read)
		return prefix;
	read = TRUE;
	g_autofree char *mf = sys_path("/proc/device-tree/model"), *model = NULL;
	g_autofree char *tf = sys_path(DATA "/models.txt"), *table = NULL;
	if (!g_file_get_contents(mf, &model, NULL, NULL) || !g_file_get_contents(tf, &table, NULL, NULL))
		return NULL;
	g_strstrip(model);
	g_auto(GStrv) lines = g_strsplit(table, "\n", -1);
	for (char **l = lines; *l && !prefix; l++) {
		g_auto(GStrv) f = g_strsplit(*l, "|", 4);
		if (g_strv_length(f) == 4 && !strcmp(f[0], model))
			prefix = !strcmp(f[1], "imac-g4") ? "DVI" : !strcmp(f[1], "emac") ? "VGA" : NULL;
	}
	return prefix;
}

static void read_screens(gboolean probe)
{
	for (int i = 0; i < n_screens; i++)
		g_array_unref(screens[i].sizes);
	n_screens = 0;
	Window root = DefaultRootWindow(dpy);
	/* Probing asks each connector what's plugged in: what Detect Displays is for. */
	XRRScreenResources *res = probe ? XRRGetScreenResources(dpy, root) : XRRGetScreenResourcesCurrent(dpy, root);
	if (!res)
		return;
	layout_current(dpy, res, &cur);
	for (int i = 0; i < res->noutput && n_screens < (int)G_N_ELEMENTS(screens); i++) {
		XRROutputInfo *o = XRRGetOutputInfo(dpy, res, res->outputs[i]);
		if (!o || o->connection != RR_Connected) {
			if (o)
				XRRFreeOutputInfo(o);
			continue;
		}
		ScreenInfo *s = &screens[n_screens++];
		g_strlcpy(s->name, o->name, sizeof s->name);
		s->builtin = output_is_builtin(o->name);
		if (s->builtin)
			g_strlcpy(s->label, "Built-in Display", sizeof s->label);
		else if (!edid_name(res->outputs[i], s->label, sizeof s->label))
			g_strlcpy(s->label, connector_label(o->name) ? connector_label(o->name) : o->name, sizeof s->label);
		s->sizes = g_array_new(FALSE, FALSE, 2 * sizeof(int));
		s->pref_w = s->pref_h = 0;
		for (int m = 0; m < o->nmode; m++) {
			const XRRModeInfo *mi = mode_info(res, o->modes[m]);
			if (!mi || (mi->modeFlags & RR_Interlace))
				continue;
			int wh[2] = {(int)mi->width, (int)mi->height};
			if (m < o->npreferred && !s->pref_w) {
				s->pref_w = wh[0];
				s->pref_h = wh[1];
			}
			gboolean have = FALSE;
			for (guint k = 0; k < s->sizes->len && !have; k++)
				have = !memcmp(&g_array_index(s->sizes, int, 2 * k), wh, sizeof wh);
			if (!have)
				g_array_append_val(s->sizes, wh);
		}
		g_array_sort(s->sizes, by_area);
		XRRFreeOutputInfo(o);
	}
	XRRFreeScreenResources(res);
	/* (On an iMac G4 or an eMac nothing says "built in": the first of its panel's kind,
	 * in the order the graphics driver gives its connectors, is.) */
	gboolean have_builtin = FALSE;
	for (int i = 0; i < n_screens; i++)
		have_builtin |= screens[i].builtin;
	const char *panel = have_builtin ? NULL : allinone_panel();
	for (int i = 0; panel && i < n_screens; i++)
		if (g_str_has_prefix(screens[i].name, panel)) {
			screens[i].builtin = TRUE;
			g_strlcpy(screens[i].label, "Built-in Display", sizeof screens[i].label);
			break;
		}
	if (selected >= n_screens)
		selected = 0;
}

static ScreenPlace *place_of(const char *name)
{
	for (int i = 0; i < cur.n; i++)
		if (!strcmp(cur.s[i].name, name))
			return &cur.s[i];
	return NULL;
}

static gboolean mirrored(void)
{
	ScreenPlace *first = NULL;
	int on = 0;
	for (int i = 0; i < cur.n; i++) {
		ScreenPlace *s = &cur.s[i];
		if (!s->on)
			continue;
		on++;
		if (!first)
			first = s;
		else if (s->x != first->x || s->y != first->y || s->w != first->w || s->h != first->h)
			return FALSE;
	}
	return on > 1;
}

/* ---- Changing them, and keeping or going back ---- */

static void fill(void);

static void on_keep_tick_label(GtkWidget *label, int left)
{
	g_autofree char *s = g_strdup_printf("If you don't answer, the screens go back as they were in %d second%s.", left,
					     left == 1 ? "" : "s");
	gtk_label_set_text(GTK_LABEL(label), s);
}

static int keep_left;
static gboolean keep_tick(gpointer d)
{
	if (--keep_left <= 0) {
		gtk_dialog_response(GTK_DIALOG(d), GTK_RESPONSE_CANCEL);
		return G_SOURCE_REMOVE;
	}
	on_keep_tick_label(g_object_get_data(G_OBJECT(d), "label"), keep_left);
	return G_SOURCE_CONTINUE;
}

/* Put the screens so; ask whether to keep it (unless only their places changed). */
static void change(const ScreenLayout *want, gboolean ask)
{
	ScreenLayout before = cur;
	g_autofree char *error = NULL;
	if (!layout_apply(dpy, want, &error)) {
		message("The screens couldn't be set that way.", error);
		layout_apply(dpy, &before, &error);
		read_screens(FALSE);
		fill();
		return;
	}
	gboolean keep = TRUE;
	if (ask) {
		/* Wait for the screens to settle before asking: the window moves with them. */
		while (gtk_events_pending())
			gtk_main_iteration();
		GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(settings_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						      GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "Keep these display settings?");
		gtk_window_set_title(GTK_WINDOW(d), "Keep Display Settings");
		gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER);
		GtkWidget *area = gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(d));
		GtkWidget *label = gtk_label_new("");
		gtk_box_pack_start(GTK_BOX(area), label, FALSE, FALSE, 0);
		gtk_widget_show(label);
		g_object_set_data(G_OBJECT(d), "label", label);
		keep_left = 15;
		on_keep_tick_label(label, keep_left);
		gtk_dialog_add_button(GTK_DIALOG(d), "Go Back", GTK_RESPONSE_CANCEL);
		GtkWidget *k = gtk_dialog_add_button(GTK_DIALOG(d), "Keep", GTK_RESPONSE_OK);
		gtk_style_context_add_class(gtk_widget_get_style_context(k), "suggested-action");
		gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
		guint t = g_timeout_add_seconds(1, keep_tick, d);
		keep = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK;
		if (keep_left > 0)
			g_source_remove(t);
		gtk_widget_destroy(d);
	}
	if (!keep) {
		g_clear_pointer(&error, g_free);
		layout_apply(dpy, &before, &error);
	} else {
		XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, DefaultRootWindow(dpy));
		if (res) {
			ScreenLayout now;
			layout_current(dpy, res, &now);
			layout_save(dpy, res, &now);
			XRRFreeScreenResources(res);
		}
	}
	/* A new screen's gamma ramp starts straight: the night tint again. */
	NightTint t;
	night_tint_load(&t);
	if (night_tint_wanted(&t))
		apply_night_tint(dpy, TRUE, t.warmth);
	read_screens(FALSE);
	fill();
}

/* The sizes another screen beside this one keeps its side when this one's size changes. */
static void resize_in(ScreenLayout *l, const char *name, int w, int h, double rate)
{
	ScreenPlace *s = NULL;
	for (int i = 0; i < l->n; i++)
		if (!strcmp(l->s[i].name, name))
			s = &l->s[i];
	if (!s)
		return;
	int ox = s->x, oy = s->y, ow = s->w, oh = s->h;
	gboolean was_mirror = mirrored();
	s->on = TRUE;
	s->w = w;
	s->h = h;
	s->rate = rate;
	for (int i = 0; i < l->n; i++) {
		ScreenPlace *o = &l->s[i];
		if (o == s || !o->on)
			continue;
		if (was_mirror) {
			continue;   /* (mirroring: set_size changes them all) */
		}
		if (o->x >= ox + ow)
			o->x += w - ow;     /* it was to the right: still touching */
		if (o->y >= oy + oh)
			o->y += h - oh;     /* below */
	}
}

static void on_size(GtkComboBox *c, gpointer u)
{
	(void)u;
	if (filling || selected >= n_screens)
		return;
	ScreenInfo *s = &screens[selected];
	int i = gtk_combo_box_get_active(c);
	if (i < 0 || i >= (int)s->sizes->len)
		return;
	int w = g_array_index(s->sizes, int, 2 * i), h = g_array_index(s->sizes, int, 2 * i + 1);
	ScreenLayout want = cur;
	if (mirrored()) {
		/* Mirrored: every screen the same size, if they all can. */
		for (int k = 0; k < want.n; k++)
			if (want.s[k].on) {
				want.s[k].w = w;
				want.s[k].h = h;
				want.s[k].rate = 0;
			}
	} else {
		resize_in(&want, s->name, w, h, 0);
	}
	change(&want, TRUE);
}

static void on_rate(GtkComboBox *c, gpointer u)
{
	(void)u;
	if (filling || selected >= n_screens)
		return;
	const char *id = gtk_combo_box_get_active_id(c);
	ScreenPlace *p = place_of(screens[selected].name);
	if (!id || !p || !p->on)
		return;
	ScreenLayout want = cur;
	for (int k = 0; k < want.n; k++)
		if (!strcmp(want.s[k].name, p->name))
			want.s[k].rate = g_ascii_strtod(id, NULL);
	change(&want, TRUE);
}

static void on_mirror(GtkToggleButton *b, gpointer u)
{
	(void)u;
	if (filling)
		return;
	ScreenLayout want = cur;
	if (gtk_toggle_button_get_active(b)) {
		/* The biggest size every screen can show. */
		int bw = 0, bh = 0;
		ScreenInfo *a = &screens[0];
		for (guint i = 0; i < a->sizes->len && !bw; i++) {
			int w = g_array_index(a->sizes, int, 2 * i), h = g_array_index(a->sizes, int, 2 * i + 1);
			gboolean all = TRUE;
			for (int k = 1; k < n_screens && all; k++) {
				gboolean has = FALSE;
				for (guint j = 0; j < screens[k].sizes->len && !has; j++)
					has = g_array_index(screens[k].sizes, int, 2 * j) == w && g_array_index(screens[k].sizes, int, 2 * j + 1) == h;
				all = has;
			}
			if (all) {
				bw = w;
				bh = h;
			}
		}
		if (!bw) {
			message("These screens have no size in common, so they can't show the same picture.",
				"Put them side by side instead.");
			filling = TRUE;
			gtk_toggle_button_set_active(b, FALSE);
			filling = FALSE;
			return;
		}
		for (int k = 0; k < want.n; k++) {
			want.s[k].on = TRUE;
			want.s[k].w = bw;
			want.s[k].h = bh;
			want.s[k].rate = 0;
			want.s[k].x = want.s[k].y = 0;
		}
	} else {
		/* Side by side: the built-in screen first, each at its best size. */
		int x = 0;
		for (int pass = 0; pass < 2; pass++)
			for (int k = 0; k < want.n; k++) {
				ScreenInfo *s = NULL;
				for (int j = 0; j < n_screens; j++)
					if (!strcmp(screens[j].name, want.s[k].name))
						s = &screens[j];
				if (!s || s->builtin != (pass == 0))
					continue;
				want.s[k].on = TRUE;
				want.s[k].w = s->pref_w ? s->pref_w : g_array_index(s->sizes, int, 0);
				want.s[k].h = s->pref_h ? s->pref_h : g_array_index(s->sizes, int, 1);
				want.s[k].rate = 0;
				want.s[k].x = x;
				want.s[k].y = 0;
				x += want.s[k].w;
			}
	}
	change(&want, TRUE);
}

static void on_which(GtkComboBox *c, gpointer u)
{
	(void)u;
	if (filling)
		return;
	selected = MAX(gtk_combo_box_get_active(c), 0);
	fill();
}

static void on_detect(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	read_screens(TRUE);
	fill();
}

/* ---- The arrangement: the screens drawn small, to drag beside one another ---- */

static double view_k, view_x0, view_y0;     /* screen pixels -> the drawing's */
static int drag = -1;                       /* index into cur.s, while dragging */
static double drag_dx, drag_dy, drag_px, drag_py;
static gboolean dragged;
static int bar_drag = -1;                   /* the main display's, while its menu bar is dragged */

/* The main display, with the menu bar and the Dock: RandR's primary output, or (none
 * said, as g4-shell takes it then) the one at the screen's top left. */
static int main_of(const ScreenLayout *l)
{
	int best = -1;
	for (int i = 0; i < l->n; i++) {
		if (!l->s[i].on)
			continue;
		if (l->s[i].primary)
			return i;
		if (best < 0 || l->s[i].y < l->s[best].y || (l->s[i].y == l->s[best].y && l->s[i].x < l->s[best].x))
			best = i;
	}
	return best < 0 ? 0 : best;
}

/* The white bar on the main display's picture: (x, y) its top left, w x h. */
static double bar_h(double sh)
{
	return MAX(3, sh * .045);
}

static void view_fit(int aw, int ah)
{
	int minx = G_MAXINT, miny = G_MAXINT, maxx = G_MININT, maxy = G_MININT;
	for (int i = 0; i < cur.n; i++) {
		ScreenPlace *s = &cur.s[i];
		if (!s->on)
			continue;
		minx = MIN(minx, s->x);
		miny = MIN(miny, s->y);
		maxx = MAX(maxx, s->x + s->w);
		maxy = MAX(maxy, s->y + s->h);
	}
	if (minx > maxx) {
		view_k = 0;
		return;
	}
	/* Room for a screen dragged to any side. */
	view_k = MIN((aw - 40.0) / (maxx - minx), (ah - 40.0) / (maxy - miny));
	view_k = MIN(view_k, .16);
	view_x0 = (aw - (maxx - minx) * view_k) / 2 - minx * view_k;
	view_y0 = (ah - (maxy - miny) * view_k) / 2 - miny * view_k;
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

static int screen_index(const char *name)
{
	for (int i = 0; i < n_screens; i++)
		if (!strcmp(screens[i].name, name))
			return i;
	return -1;
}

static int hit(double px, double py);

static gboolean on_arrange_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	int aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
	if (drag < 0)
		view_fit(aw, ah);
	if (view_k <= 0)
		return FALSE;
	PangoLayout *pl = gtk_widget_create_pango_layout(w, NULL);
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < cur.n; i++) {
			ScreenPlace *s = &cur.s[i];
			/* The one being dragged on top. */
			if (!s->on || (pass == 0) == (i == drag))
				continue;
			double x = view_x0 + s->x * view_k, y = view_y0 + s->y * view_k, sw = s->w * view_k, sh = s->h * view_k;
			if (i == drag) {
				x = drag_px - drag_dx;
				y = drag_py - drag_dy;
			}
			x = round(x) + .5;
			y = round(y) + .5;
			sw = round(sw) - 1;
			sh = round(sh) - 1;
			cairo_save(cr);
			rounded(cr, x, y, sw, sh, 3);
			cairo_clip(cr);
			if (wall_thumb) {
				double k = MAX(sw / cairo_image_surface_get_width(wall_thumb), sh / cairo_image_surface_get_height(wall_thumb));
				cairo_save(cr);
				cairo_translate(cr, x, y);
				cairo_scale(cr, k, k);
				cairo_set_source_surface(cr, wall_thumb, 0, 0);
				cairo_paint(cr);
				cairo_restore(cr);
			} else {
				cairo_set_source_rgb(cr, .24, .52, .9);
				cairo_paint(cr);
			}
			/* The menu bar is on the main screen (or, being dragged, on the one under the
			 * pointer: dropped there, that becomes the main one). */
			int bar_on = bar_drag >= 0 ? hit(drag_px, drag_py) : main_of(&cur);
			if (bar_drag >= 0 && bar_on < 0)
				bar_on = bar_drag;
			if (i == bar_on) {
				cairo_rectangle(cr, x, y, sw, bar_h(sh));
				cairo_set_source_rgba(cr, 1, 1, 1, .9);
				cairo_fill(cr);
			}
			cairo_restore(cr);
			int idx = screen_index(s->name);
			gboolean sel = idx == selected && n_screens > 1;
			rounded(cr, x, y, sw, sh, 3);
			cairo_set_source_rgba(cr, sel ? .04 : 0, sel ? .47 : 0, sel ? .94 : 0, sel ? 1 : .45);
			cairo_set_line_width(cr, sel ? 2.5 : 1);
			cairo_stroke(cr);
			g_autofree char *text = g_strdup_printf("%s\n%d × %d", idx >= 0 ? screens[idx].label : s->name, s->w, s->h);
			pango_layout_set_text(pl, text, -1);
			pango_layout_set_alignment(pl, PANGO_ALIGN_CENTER);
			int tw, th;
			pango_layout_get_pixel_size(pl, &tw, &th);
			if (tw < sw - 4 && th < sh - 4) {
				cairo_move_to(cr, x + (sw - tw) / 2 + 1, y + (sh - th) / 2 + 1);
				cairo_set_source_rgba(cr, 0, 0, 0, .55);
				pango_cairo_show_layout(cr, pl);
				cairo_move_to(cr, x + (sw - tw) / 2, y + (sh - th) / 2);
				cairo_set_source_rgb(cr, 1, 1, 1);
				pango_cairo_show_layout(cr, pl);
			}
		}
	g_object_unref(pl);
	return FALSE;
}

static int hit(double px, double py)
{
	for (int i = 0; i < cur.n; i++) {
		ScreenPlace *s = &cur.s[i];
		double x = view_x0 + s->x * view_k, y = view_y0 + s->y * view_k;
		if (s->on && px >= x && py >= y && px < x + s->w * view_k && py < y + s->h * view_k)
			return i;
	}
	return -1;
}

static gboolean on_arrange_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->button != 1 || view_k <= 0)
		return FALSE;
	int i = hit(e->x, e->y);
	if (i < 0)
		return FALSE;
	/* The white bar, taken hold of: to move the menu bar and the Dock to another display,
	 * as on the Mac. (A few pixels more than it shows, so it's easy to catch.) */
	if (i == main_of(&cur) && cur.n > 1 && !mirrored() &&
	    e->y - (view_y0 + cur.s[i].y * view_k) < bar_h(cur.s[i].h * view_k) + 4) {
		bar_drag = i;
		drag_px = e->x;
		drag_py = e->y;
		gtk_widget_queue_draw(w);
		return TRUE;
	}
	int idx = screen_index(cur.s[i].name);
	if (idx >= 0 && idx != selected) {
		selected = idx;
		fill();
	}
	if (!mirrored()) {
		drag = i;
		dragged = FALSE;
		drag_dx = e->x - (view_x0 + cur.s[i].x * view_k);
		drag_dy = e->y - (view_y0 + cur.s[i].y * view_k);
		drag_px = e->x;
		drag_py = e->y;
	}
	gtk_widget_queue_draw(w);
	return TRUE;
}

static gboolean on_arrange_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)u;
	if (bar_drag >= 0) {
		drag_px = e->x;
		drag_py = e->y;
		gtk_widget_queue_draw(w);
		return TRUE;
	}
	if (drag < 0)
		return FALSE;
	dragged |= fabs(e->x - drag_px) > 2 || fabs(e->y - drag_py) > 2;
	drag_px = e->x;
	drag_py = e->y;
	gtk_widget_queue_draw(w);
	return TRUE;
}

/* Where a screen dropped at (x, y) goes: touching the nearest other screen, along
 * whichever side is nearest, its edges lined up with that screen's when they're close. */
static void snap(const ScreenLayout *l, int me, int *px, int *py)
{
	const ScreenPlace *d = &l->s[me];
	double best = 1e18;
	int bx = *px, by = *py;
	int line_up = (int)(12 / MAX(view_k, .01));     /* 12 pixels in the drawing */
	for (int i = 0; i < l->n; i++) {
		const ScreenPlace *o = &l->s[i];
		if (i == me || !o->on)
			continue;
		for (int side = 0; side < 4; side++) {
			int x, y;
			if (side < 2) {         /* right of it, left of it */
				x = side == 0 ? o->x + o->w : o->x - d->w;
				y = CLAMP(*py, o->y - d->h + 1, o->y + o->h - 1);
				if (abs(y - o->y) < line_up)
					y = o->y;
				else if (abs(y + d->h - o->y - o->h) < line_up)
					y = o->y + o->h - d->h;
			} else {                /* below it, above it */
				y = side == 2 ? o->y + o->h : o->y - d->h;
				x = CLAMP(*px, o->x - d->w + 1, o->x + o->w - 1);
				if (abs(x - o->x) < line_up)
					x = o->x;
				else if (abs(x + d->w - o->x - o->w) < line_up)
					x = o->x + o->w - d->w;
			}
			double dist = hypot(x - *px, y - *py);
			if (dist < best) {
				best = dist;
				bx = x;
				by = y;
			}
		}
	}
	*px = bx;
	*py = by;
}

static gboolean on_arrange_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u; (void)e;
	if (bar_drag >= 0) {
		int from = bar_drag, to = hit(e->x, e->y);
		bar_drag = -1;
		if (to >= 0 && to != from) {
			/* The display it was dropped on is the main one now: g4-shell moves the
			 * menu bar and the Dock there. Kept with the arrangement. */
			ScreenLayout want = cur;
			for (int k = 0; k < want.n; k++)
				want.s[k].primary = k == to;
			change(&want, FALSE);
		}
		gtk_widget_queue_draw(w);
		return TRUE;
	}
	if (drag < 0)
		return FALSE;
	int i = drag;
	drag = -1;
	if (dragged) {
		ScreenLayout want = cur;
		int x = (int)lround((drag_px - drag_dx - view_x0) / view_k);
		int y = (int)lround((drag_py - drag_dy - view_y0) / view_k);
		snap(&want, i, &x, &y);
		want.s[i].x = x;
		want.s[i].y = y;
		/* Only the places changed: nothing to keep or go back from. */
		change(&want, FALSE);
	}
	gtk_widget_queue_draw(w);
	return TRUE;
}

/* ---- Brightness ---- */

static char *backlight_file(const char *what)
{
	g_autofree char *rel = g_build_filename("/sys/class/backlight", backlight, what, NULL);
	return sys_path(rel);
}

static int read_int(const char *path)
{
	g_autofree char *s = NULL;
	return g_file_get_contents(path, &s, NULL, NULL) ? atoi(s) : -1;
}

/* The backlight to use: firmware's, then the platform's, then the graphics driver's
 * (as elogind and the kernel's own documentation put them). */
static void find_backlight(void)
{
	g_autofree char *dir = sys_path("/sys/class/backlight");
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	int best = 99;
	for (const char *n; d && (n = g_dir_read_name(d));) {
		g_autofree char *tf = g_build_filename(dir, n, "type", NULL), *type = NULL;
		int rank = 2;
		if (g_file_get_contents(tf, &type, NULL, NULL))
			rank = g_str_has_prefix(type, "firmware") ? 0 : g_str_has_prefix(type, "platform") ? 1 : 2;
		if (rank < best) {
			best = rank;
			g_free(backlight);
			backlight = g_strdup(n);
		}
	}
	if (backlight) {
		g_autofree char *mf = backlight_file("max_brightness");
		bright_max = read_int(mf);
	}
}

static void on_helper_brightness(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	static gboolean said;
	if (!ok && error && !said) {
		said = TRUE;
		message("The brightness couldn't be changed.", error);
	}
}

static void set_brightness_helper(int v)
{
	char level[16];
	g_snprintf(level, sizeof level, "%d", v);
	const char *args[] = {"brightness", backlight, level, NULL};
	run_helper(args, NULL, on_helper_brightness, NULL);
}

static void on_logind_set(GObject *o, GAsyncResult *res, gpointer u)
{
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(o), res, &e);
	if (!r)
		set_brightness_helper(GPOINTER_TO_INT(u));
}

static char *session_path;

static gboolean bright_apply(gpointer u)
{
	(void)u;
	bright_timer = 0;
	int v = (int)gtk_range_get_value(GTK_RANGE(bright_scale));
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
	if (bus && !session_path) {
		g_autoptr(GVariant) r = g_dbus_connection_call_sync(bus, "org.freedesktop.login1", "/org/freedesktop/login1",
								    "org.freedesktop.login1.Manager", "GetSessionByPID",
								    g_variant_new("(u)", (guint32)getpid()), G_VARIANT_TYPE("(o)"),
								    G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
		if (r)
			g_variant_get(r, "(o)", &session_path);
	}
	if (bus && session_path)
		g_dbus_connection_call(bus, "org.freedesktop.login1", session_path, "org.freedesktop.login1.Session", "SetBrightness",
				       g_variant_new("(ssu)", "backlight", backlight, (guint32)v), NULL, G_DBUS_CALL_FLAGS_NONE, 2000,
				       NULL, on_logind_set, GINT_TO_POINTER(v));
	else
		set_brightness_helper(v);
	if (bus)
		g_object_unref(bus);
	return G_SOURCE_REMOVE;
}

static void on_bright(GtkRange *r, gpointer u)
{
	(void)r; (void)u;
	if (filling)
		return;
	if (bright_timer)
		g_source_remove(bright_timer);
	bright_timer = g_timeout_add(80, bright_apply, NULL);
}

/* The brightness keys change it too: follow them while the pane is open. */
static gboolean bright_follow(gpointer u)
{
	(void)u;
	if (!backlight || bright_timer)
		return G_SOURCE_CONTINUE;
	g_autofree char *f = backlight_file("actual_brightness");
	int v = read_int(f);
	if (v >= 0 && v != (int)gtk_range_get_value(GTK_RANGE(bright_scale))) {
		filling = TRUE;
		gtk_range_set_value(GTK_RANGE(bright_scale), v);
		filling = FALSE;
	}
	return G_SOURCE_CONTINUE;
}

/* ---- The night tint ---- */

static gboolean clock_24(void)
{
	g_autofree char *f = config_path("clock");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	return kv_get_bool(kv, "24-hour", FALSE);
}

static void fill_times(GtkWidget *combo)
{
	gboolean h24 = clock_24();
	for (int m = 0; m < 24 * 60; m += 30) {
		char id[8], text[16];
		g_snprintf(id, sizeof id, "%d", m);
		if (h24)
			g_snprintf(text, sizeof text, "%02d:%02d", m / 60, m % 60);
		else
			g_snprintf(text, sizeof text, "%d:%02d %s", (m / 60 + 11) % 12 + 1, m % 60, m < 720 ? "am" : "pm");
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), id, text);
	}
}

static void tint_changed(void)
{
	if (filling)
		return;
	NightTint t;
	night_tint_load(&t);
	t.mode = MAX(gtk_combo_box_get_active(GTK_COMBO_BOX(tint_combo)), 0);
	t.warmth = (int)gtk_range_get_value(GTK_RANGE(tint_scale));
	const char *from = gtk_combo_box_get_active_id(GTK_COMBO_BOX(from_combo)), *to = gtk_combo_box_get_active_id(GTK_COMBO_BOX(to_combo));
	if (from)
		t.from = atoi(from);
	if (to)
		t.to = atoi(to);
	night_tint_save(&t);
	apply_night_tint(dpy, night_tint_wanted(&t), t.warmth);
	XFlush(dpy);
	row_set_visible(hours_row, t.mode == 2);
	gtk_widget_set_sensitive(tint_scale, t.mode != 0);
}
static void on_tint_combo(GtkComboBox *c, gpointer u) { (void)c; (void)u; tint_changed(); }
static void on_tint_scale(GtkRange *r, gpointer u) { (void)r; (void)u; tint_changed(); }

static void set_time_combo(GtkWidget *c, int minutes)
{
	char id[8];
	g_snprintf(id, sizeof id, "%d", minutes - minutes % 30);
	gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), id);
}

/* ---- The pane ---- */

/* The controls from what X says now. */
static void fill(void)
{
	filling = TRUE;
	gboolean several = n_screens > 1;
	gtk_widget_set_visible(arrange_group, several);
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(which_combo));
	for (int i = 0; i < n_screens; i++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(which_combo), screens[i].label);
	gtk_combo_box_set_active(GTK_COMBO_BOX(which_combo), selected);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(mirror_check), mirrored());

	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(size_combo));
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(rate_combo));
	if (selected < n_screens) {
		ScreenInfo *s = &screens[selected];
		ScreenPlace *p = place_of(s->name);
		int active = -1;
		for (guint i = 0; i < s->sizes->len; i++) {
			int w = g_array_index(s->sizes, int, 2 * i), h = g_array_index(s->sizes, int, 2 * i + 1);
			g_autofree char *t = g_strdup_printf("%d × %d%s", w, h, w == s->pref_w && h == s->pref_h ? "  (recommended)" : "");
			gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(size_combo), t);
			if (p && p->on && p->w == w && p->h == h)
				active = (int)i;
		}
		gtk_combo_box_set_active(GTK_COMBO_BOX(size_combo), active);
		/* The rates this size comes at. */
		XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, DefaultRootWindow(dpy));
		for (int o = 0; res && o < res->noutput; o++) {
			XRROutputInfo *oi = XRRGetOutputInfo(dpy, res, res->outputs[o]);
			if (oi && !strcmp(oi->name, s->name) && p && p->on) {
				GArray *seen = g_array_new(FALSE, FALSE, sizeof(int));
				for (int m = 0; m < oi->nmode; m++) {
					const XRRModeInfo *mi = mode_info(res, oi->modes[m]);
					if (!mi || (int)mi->width != p->w || (int)mi->height != p->h || (mi->modeFlags & RR_Interlace))
						continue;
					double r = mode_rate(mi);
					int key = (int)lround(r * 100);
					gboolean dup = FALSE;
					for (guint k = 0; k < seen->len; k++)
						dup |= g_array_index(seen, int, k) == key;
					if (dup)
						continue;
					g_array_append_val(seen, key);
					char id[G_ASCII_DTOSTR_BUF_SIZE];
					g_ascii_formatd(id, sizeof id, "%.2f", r);
					/* (A screen that doesn't say, as a virtual one: no rate to show.) */
					g_autofree char *t = r < 1 ? g_strdup("—") : fabs(r - lround(r)) < .05 ? g_strdup_printf("%ld Hz", lround(r))
									: g_strdup_printf("%.2f Hz", r);
					gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(rate_combo), id, t);
					if (fabs(r - p->rate) < .02)
						gtk_combo_box_set_active_id(GTK_COMBO_BOX(rate_combo), id);
				}
				g_array_unref(seen);
			}
			if (oi)
				XRRFreeOutputInfo(oi);
		}
		if (res)
			XRRFreeScreenResources(res);
		gtk_widget_set_sensitive(rate_combo, gtk_tree_model_iter_n_children(gtk_combo_box_get_model(GTK_COMBO_BOX(rate_combo)), NULL) > 1);
		/* Brightness: the built-in screen's. */
		gtk_widget_set_visible(bright_group, backlight && bright_max > 0 && (s->builtin || n_screens == 1));
		if (backlight) {
			g_autofree char *f = backlight_file("actual_brightness");
			gtk_range_set_value(GTK_RANGE(bright_scale), MAX(read_int(f), 0));
		}
	}
	NightTint t;
	night_tint_load(&t);
	gtk_combo_box_set_active(GTK_COMBO_BOX(tint_combo), t.mode);
	gtk_range_set_value(GTK_RANGE(tint_scale), t.warmth);
	set_time_combo(from_combo, t.from);
	set_time_combo(to_combo, t.to);
	row_set_visible(hours_row, t.mode == 2);
	gtk_widget_set_sensitive(tint_scale, t.mode != 0);
	gtk_widget_queue_draw(arrange);
	filling = FALSE;
}

static void on_monitors_changed(GdkScreen *s, gpointer u)
{
	(void)s; (void)u;
	if (!page_box || drag >= 0)
		return;
	read_screens(FALSE);
	fill();
}

static void load_wall_thumb(void)
{
	g_autofree char *note = config_path("wallpaper"), *file = NULL;
	if (g_file_get_contents(note, &file, NULL, NULL))
		g_strstrip(file);
	if (!file || !g_file_test(file, G_FILE_TEST_IS_REGULAR)) {
		g_free(file);
		file = sys_path(DATA "/wallpapers/aoraki-dusk.jpg");
	}
	g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
	g_autofree char *small = g_build_filename(dir, "thumbs", base, NULL);
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file_at_scale(small, 200, -1, TRUE, NULL);
	if (!p)
		p = gdk_pixbuf_new_from_file_at_scale(file, 200, 150, TRUE, NULL);
	g_clear_pointer(&wall_thumb, cairo_surface_destroy);
	if (p)
		wall_thumb = gdk_cairo_surface_create_from_pixbuf(p, 1, NULL);
}

void displays_shown(void)
{
	load_wall_thumb();
	read_screens(FALSE);
	find_backlight();
	fill();
	if (backlight && !bright_poll)
		bright_poll = g_timeout_add_seconds(1, bright_follow, NULL);
}

void displays_hidden(void)
{
	if (bright_poll)
		g_source_remove(bright_poll);
	bright_poll = 0;
}

GtkWidget *displays_build(void)
{
	dpy = GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
	GtkWidget *page = page_box = page_new();
	int ev, er;
	if (!XRRQueryExtension(dpy, &ev, &er)) {
		group_row(group_new(page, NULL), "This screen can't be changed: X has no RandR.", NULL);
		return page;
	}

	/* Arrangement (two screens or more) */
	arrange_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(page), arrange_group, FALSE, FALSE, 0);
	GtkWidget *g = group_new(arrange_group, "Arrangement");
	arrange = gtk_drawing_area_new();
	gtk_widget_set_size_request(arrange, -1, 190);
	gtk_widget_add_events(arrange, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
	g_signal_connect(arrange, "draw", G_CALLBACK(on_arrange_draw), NULL);
	g_signal_connect(arrange, "button-press-event", G_CALLBACK(on_arrange_press), NULL);
	g_signal_connect(arrange, "motion-notify-event", G_CALLBACK(on_arrange_motion), NULL);
	g_signal_connect(arrange, "button-release-event", G_CALLBACK(on_arrange_release), NULL);
	group_add(g, arrange);
	mirror_check = gtk_check_button_new_with_label("Mirror displays: show the same picture on each");
	g_signal_connect(mirror_check, "toggled", G_CALLBACK(on_mirror), NULL);
	group_add(g, mirror_check);
	which_combo = gtk_combo_box_text_new();
	g_signal_connect(which_combo, "changed", G_CALLBACK(on_which), NULL);
	group_row(g, "Change the size of", which_combo);
	row_note(arrange_group, "Drag a display to put it where it sits beside the other. Click one to change its size below. "
				"The white bar marks the main display, with the menu bar and the Dock: drag it to another display to move them there.");

	/* The screen's size and refresh */
	g = group_new(page, "Resolution");
	size_combo = gtk_combo_box_text_new();
	g_signal_connect(size_combo, "changed", G_CALLBACK(on_size), NULL);
	group_row(g, "Resolution", size_combo);
	rate_combo = gtk_combo_box_text_new();
	g_signal_connect(rate_combo, "changed", G_CALLBACK(on_rate), NULL);
	group_row(g, "Refresh rate", rate_combo);
	GtkWidget *detect = gtk_button_new_with_label("Detect Displays");
	g_signal_connect(detect, "clicked", G_CALLBACK(on_detect), NULL);
	GtkWidget *drow = group_row(g, NULL, detect);
	gtk_box_pack_start(GTK_BOX(drow), note_new("A screen plugged in shows here; if it doesn't, detect it."), TRUE, TRUE, 0);

	/* Brightness */
	bright_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_box_pack_start(GTK_BOX(page), bright_group, FALSE, FALSE, 0);
	find_backlight();
	g = group_new(bright_group, "Built-in Display");
	group_row(g, "Brightness", slider_new(1, MAX(bright_max, 2), 1, NULL, NULL, &bright_scale));
	g_signal_connect(bright_scale, "value-changed", G_CALLBACK(on_bright), NULL);

	/* Night tint */
	g = group_new(page, "Night Tint");
	const char *modes[] = {"Off", "On", "Scheduled", NULL};
	tint_combo = combo_new(modes, 0, G_CALLBACK(on_tint_combo), NULL);
	group_row(g, "Warmer colours after dark", tint_combo);
	tint_hours = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	from_combo = gtk_combo_box_text_new();
	to_combo = gtk_combo_box_text_new();
	fill_times(from_combo);
	fill_times(to_combo);
	gtk_box_pack_start(GTK_BOX(tint_hours), gtk_label_new("From"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tint_hours), from_combo, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tint_hours), gtk_label_new("to"), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tint_hours), to_combo, FALSE, FALSE, 0);
	g_signal_connect(from_combo, "changed", G_CALLBACK(on_tint_combo), NULL);
	g_signal_connect(to_combo, "changed", G_CALLBACK(on_tint_combo), NULL);
	hours_row = group_row(g, "Hours", tint_hours);
	group_row(g, "Warmth", slider_new(0, 100, 1, "Less warm", "More warm", &tint_scale));
	g_signal_connect(tint_scale, "value-changed", G_CALLBACK(on_tint_scale), NULL);

	g_signal_connect(gdk_screen_get_default(), "monitors-changed", G_CALLBACK(on_monitors_changed), NULL);
	gtk_widget_show_all(page);
	selected = 0;
	displays_shown();
	/* (Hidden rows stay hidden when the page is shown: show_all happened already.) */
	gtk_widget_set_no_show_all(arrange_group, TRUE);
	gtk_widget_set_no_show_all(bright_group, TRUE);
	row_set_visible(hours_row, gtk_combo_box_get_active(GTK_COMBO_BOX(tint_combo)) == 2);
	return page;
}
