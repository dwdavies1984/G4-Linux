/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * launchpad.h: Launchpad (G4 Linux 27), in g4-shell, as Catalina's.
 *
 * Every program at once, in pages of seven by five over the wallpaper, blurred and
 * dimmed, with a search field at the top and a dot for each page. It comes from the
 * Dock's Launchpad (second, after Files) or F4, zooming in as it fades in. Click a
 * program to open it; Escape, or a click on the empty space, puts it away (Escape first
 * clears the search, as on the Mac). Scroll, swipe (drag across the empty space), the
 * arrow keys or Page Up and Down go from page to page; typing searches.
 *
 * Drag a program to move it; let it rest on another for a moment and they make a
 * folder, whose name you can change by clicking it. Drag one out of a folder to take it
 * out. The order is kept in ~/.config/g4linux/launchpad.
 *
 * The programs are Search's (search.h): the menu's, and the launchers in /Applications;
 * those in /Applications/Utilities start in a Utilities folder, as Catalina's in Other.
 *
 * Speed. It lives in g4-shell, rather than as a program of its own, because a GTK
 * program takes the 1 GHz G4 most of a second just to start (GTK, fonts, the icon
 * theme), and kept running instead would hold another 10 MB or more: here it costs only
 * what it draws. Each program's icon and name are made once, at the size Launchpad
 * shows them, and kept on the X server (as the Dock keeps its icons), so a frame of its
 * zoom is just copies; the wallpaper is blurred once (at a quarter size, which also
 * makes the blur wide), and scaled up as it opens. Nothing of it runs while it's away.
 *
 * With the compositor, it doesn't draw its opening and closing at all: it's drawn once,
 * as it will look, and g4-compositor fades and zooms the whole of it in and out
 * (_NET_WM_WINDOW_OPACITY and _G4_WINDOW_ZOOM, set each frame), the blurred wallpaper
 * over the desktop as Catalina's. Drawn here frame by frame, the 12-inch PowerBook
 * opened it at under 4 frames a second: each frame the whole screen again, its page
 * dots and the search field's curves drawn in software by X (134 ms a frame, and
 * g4-shell 63). Without a compositor it appears at once.
 *
 * Included by g4-shell.c after search.h.
 */

#define LP_COLS 7
#define LP_ROWS 5
#define LP_PER (LP_COLS * LP_ROWS)
#define LP_FOLDER_COLS 7
#define LP_FOLDER_ROWS 3

typedef struct LpEntry LpEntry;
struct LpEntry {
	char *id;                /* a program's: its launcher's file name, or "menu:NAME" */
	Hit *app;                /* the program (Search's list holds it); NULL for a folder */
	char *name;              /* what's shown */
	GPtrArray *kids;         /* a folder's programs (LpEntry); NULL for a program */
	cairo_surface_t *cell;   /* its icon, kept on the X server at the size shown */
	cairo_surface_t *label;  /* its name, as a mask (alpha only), kept there too */
	int cell_icon, label_w, label_h; /* the icon size they were made at; the name's size */
};

typedef struct { int icon, cw, ch, x0, y0, dots_y, label_h; } LpGeom;

static struct {
	GtkWidget *win, *fixed, *entry, *name_entry;
	GPtrArray *top;              /* LpEntry: the grid, in order */
	GPtrArray *shown;            /* what the pages show: top, or the search's finds (not owned) */
	GPtrArray *programs;         /* the program list the entries point into (a reference) */
	char *layout_mtime;          /* the layout file's time when read */
	int page, sel;
	double slide;                /* a page change in progress: 1 or -1 to 0 */
	double t;                    /* the opening's progress, 0 to 1 */
	guint anim;
	gint64 anim_start, asked_at;
	int anim_kind;               /* LP_OPENING, LP_SLIDING */
	cairo_surface_t *small;      /* the wallpaper, blurred small (kept) */
	cairo_surface_t *small_of;   /* which wallpaper that was */
	cairo_surface_t *back;       /* the background, full size, on the X server (kept: 3 MB) */
	cairo_surface_t *back_of;    /* which blurred wallpaper it was made from */
	LpGeom g;
	/* A press, and what it turned into. */
	gboolean pressed, dragging, swiping;
	double px, py, mx, my;
	LpEntry *drag;               /* what's being dragged */
	LpEntry *drag_from_folder;   /* the folder it came out of */
	int gap;                     /* where it would go, among the page's places */
	LpEntry *target;             /* resting on it: a folder in the making */
	guint target_timer, edge_timer;
	int edge_dir;
	LpEntry *folder;             /* an open folder */
	int folder_scroll;
	gboolean timing;             /* G4_SHELL_TIMING: say how long opening took */
	gboolean faded;              /* the compositor fades and zooms it (opening, closing) */
	gboolean drawn;              /* drawn once: the fade can begin */
	gboolean closing;            /* fading out: then gone */
	guint warm;                  /* the warm-up, while it runs */
	guint warm_at;
	int frames;
} lp;

enum { LP_OPENING = 1, LP_SLIDING, LP_FADING_IN, LP_FADING_OUT };

static void lp_save(void);
static void lp_close(void);

/* ------------------------------------------------------------ The entries -- */

static void lp_entry_free(gpointer p)
{
	LpEntry *e = p;
	g_free(e->id);
	g_free(e->name);
	if (e->kids)
		g_ptr_array_unref(e->kids);
	if (e->cell)
		cairo_surface_destroy(e->cell);
	if (e->label)
		cairo_surface_destroy(e->label);
	g_free(e);
}

static char *lp_id_of(Hit *h)
{
	if (h->path) {
		return g_path_get_basename(h->path);
	}
	return g_strconcat("menu:", h->name, NULL);
}

/* Pictures already made, while the grid is made again (a program installed or removed):
 * by program, name and icon, so only the new and the changed are drawn again. */
static GHashTable *lp_kept;

static char *lp_kept_key(Hit *h, const char *id)
{
	return g_strconcat(id, "\n", h->name, "\n", h->icon ? h->icon : "", NULL);
}

static LpEntry *lp_program(Hit *h)
{
	LpEntry *e = g_new0(LpEntry, 1);
	e->id = lp_id_of(h);
	e->app = h;
	e->name = g_strdup(h->name);
	g_autofree char *key = lp_kept ? lp_kept_key(h, e->id) : NULL;
	LpEntry *was = key ? g_hash_table_lookup(lp_kept, key) : NULL;
	if (was) {
		e->cell = was->cell, e->label = was->label;
		e->cell_icon = was->cell_icon, e->label_w = was->label_w, e->label_h = was->label_h;
		was->cell = was->label = NULL;
		g_hash_table_remove(lp_kept, key);
	}
	return e;
}

static LpEntry *lp_folder_new(const char *name)
{
	LpEntry *e = g_new0(LpEntry, 1);
	e->name = g_strdup(name);
	e->kids = g_ptr_array_new_with_free_func(lp_entry_free);
	return e;
}

static void lp_uncell(LpEntry *e)
{
	g_clear_pointer(&e->cell, cairo_surface_destroy);
	g_clear_pointer(&e->label, cairo_surface_destroy);
}

static char *lp_file(void) { return settings_file("launchpad"); }

/* By name as people count: "Program 2" before "Program 10", any case. */
static int lp_by_name(gconstpointer a, gconstpointer b)
{
	g_autofree char *x = g_utf8_casefold((*(LpEntry *const *)a)->name, -1), *y = g_utf8_casefold((*(LpEntry *const *)b)->name, -1);
	return strverscmp(x, y);
}

/* The grid as kept, or (the first time) every program by name, with the Utilities
 * folder's in a folder of their own. Programs new since are added at the end; ones that
 * have gone are left out. */
static void lp_build(void)
{
	sr_load_programs();
	if (lp.top && lp.programs == sr_programs) {
		/* The same programs as last time: only the file may have changed. */
		g_autofree char *f = lp_file();
		GStatBuf st;
		g_autofree char *mt = g_stat(f, &st) == 0 ? g_strdup_printf("%ld", (long)st.st_mtime) : g_strdup("");
		if (!g_strcmp0(mt, lp.layout_mtime))
			return;
	}
	/* The old grid stays until the new one has taken its pictures. */
	GPtrArray *old_top = lp.top, *old_programs = lp.programs;
	lp_kept = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (guint i = 0; old_top && i < old_top->len; i++) {
		LpEntry *t = old_top->pdata[i];
		guint n = t->kids ? t->kids->len : 1;
		for (guint j = 0; j < n; j++) {
			LpEntry *e = t->kids ? t->kids->pdata[j] : t;
			if (e->app && e->cell)
				g_hash_table_insert(lp_kept, lp_kept_key(e->app, e->id), e);
		}
	}
	lp.programs = g_ptr_array_ref(sr_programs);
	lp.top = g_ptr_array_new_with_free_func(lp_entry_free);
	g_autoptr(GHashTable) by_id = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (guint i = 0; i < sr_programs->len; i++) {
		Hit *h = sr_programs->pdata[i];
		if (h->cmd && strstr(h->cmd, "--open launchpad"))
			continue;                       /* (not in its own grid) */
		char *id = lp_id_of(h);
		if (!g_hash_table_contains(by_id, id))
			g_hash_table_insert(by_id, id, h);
		else
			g_free(id);
	}
	g_autoptr(GHashTable) used = g_hash_table_new(g_str_hash, g_str_equal);
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = lp_file();
	GStatBuf st;
	g_free(lp.layout_mtime);
	lp.layout_mtime = g_stat(f, &st) == 0 ? g_strdup_printf("%ld", (long)st.st_mtime) : g_strdup("");
	if (g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL)) {
		g_auto(GStrv) order = g_key_file_get_string_list(k, "Launchpad", "Order", NULL, NULL);
		for (char **o = order; o && *o; o++) {
			if (g_str_has_prefix(*o, "folder:")) {
				g_autofree char *group = g_strdup_printf("Folder %s", *o + 7);
				g_autofree char *name = g_key_file_get_string(k, group, "Name", NULL);
				g_auto(GStrv) ids = g_key_file_get_string_list(k, group, "Items", NULL, NULL);
				LpEntry *fo = lp_folder_new(name ? name : "Folder");
				for (char **i = ids; i && *i; i++) {
					Hit *h = g_hash_table_lookup(by_id, *i);
					if (h && !g_hash_table_contains(used, *i)) {
						LpEntry *e = lp_program(h);
						g_hash_table_add(used, e->id);
						g_ptr_array_add(fo->kids, e);
					}
				}
				if (fo->kids->len > 1)
					g_ptr_array_add(lp.top, fo);
				else {
					if (fo->kids->len)
						g_ptr_array_add(lp.top, g_ptr_array_steal_index(fo->kids, 0));
					lp_entry_free(fo);
				}
				continue;
			}
			Hit *h = g_hash_table_lookup(by_id, *o);
			if (h && !g_hash_table_contains(used, *o)) {
				LpEntry *e = lp_program(h);
				g_hash_table_add(used, e->id);
				g_ptr_array_add(lp.top, e);
			}
		}
	}
	/* The rest: by name, the Utilities in their folder if it's the first time. */
	gboolean first = lp.top->len == 0;
	g_autoptr(GPtrArray) rest = g_ptr_array_new();
	LpEntry *util = first ? lp_folder_new("Utilities") : NULL;
	GHashTableIter it;
	gpointer key, val;
	g_hash_table_iter_init(&it, by_id);
	while (g_hash_table_iter_next(&it, &key, &val)) {
		if (g_hash_table_contains(used, key))
			continue;
		Hit *h = val;
		LpEntry *e = lp_program(h);
		if (util && h->path && strstr(h->path, "/Applications/Utilities/"))
			g_ptr_array_add(util->kids, e);
		else
			g_ptr_array_add(rest, e);
	}
	g_ptr_array_sort(rest, lp_by_name);
	for (guint i = 0; i < rest->len; i++)
		g_ptr_array_add(lp.top, rest->pdata[i]);
	if (util && util->kids->len > 1) {
		g_ptr_array_sort(util->kids, lp_by_name);
		g_ptr_array_add(lp.top, util);
	} else if (util) {
		while (util->kids->len)
			g_ptr_array_add(lp.top, g_ptr_array_steal_index(util->kids, 0));
		lp_entry_free(util);
	}
	g_clear_pointer(&lp_kept, g_hash_table_destroy);
	if (old_top)
		g_ptr_array_unref(old_top);
	if (old_programs)
		g_ptr_array_unref(old_programs);
}

/* ~/.config/g4linux/launchpad: Order= the grid, a program by its launcher's name (or
 * menu:NAME), a folder as folder:N, and [Folder N] its Name= and Items=. */
static void lp_save(void)
{
	if (!lp.top)
		return;
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autoptr(GPtrArray) order = g_ptr_array_new_with_free_func(g_free);
	int folders = 0;
	for (guint i = 0; i < lp.top->len; i++) {
		LpEntry *e = lp.top->pdata[i];
		if (!e->kids) {
			g_ptr_array_add(order, g_strdup(e->id));
			continue;
		}
		folders++;
		g_ptr_array_add(order, g_strdup_printf("folder:%d", folders));
		g_autofree char *group = g_strdup_printf("Folder %d", folders);
		g_key_file_set_string(k, group, "Name", e->name);
		const char **ids = g_new0(const char *, e->kids->len + 1);
		for (guint j = 0; j < e->kids->len; j++)
			ids[j] = ((LpEntry *)e->kids->pdata[j])->id;
		g_key_file_set_string_list(k, group, "Items", ids, e->kids->len);
		g_free(ids);
	}
	g_key_file_set_string_list(k, "Launchpad", "Order", (const char *const *)order->pdata, order->len);
	g_key_file_set_comment(k, NULL, NULL, " Launchpad's programs, in order (g4-shell keeps this as you arrange them).", NULL);
	g_autofree char *f = lp_file(), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_key_file_save_to_file(k, f, NULL);
	GStatBuf st;
	g_free(lp.layout_mtime);
	lp.layout_mtime = g_stat(f, &st) == 0 ? g_strdup_printf("%ld", (long)st.st_mtime) : g_strdup("");
}

/* A name for a new folder: the two programs' shared shelf in the menu, else Untitled. */
static char *lp_folder_name(LpEntry *a, LpEntry *b)
{
	const char *ga = a->app && a->app->detail ? strrchr(a->app->detail, ' ') : NULL;
	const char *gb = b->app && b->app->detail ? strrchr(b->app->detail, ' ') : NULL;
	if (ga && gb && !strcmp(ga, gb) && ga[1] && strcmp(ga + 1, "Programs"))
		return g_strdup(ga + 1);
	return g_strdup("Untitled");
}

/* ---------------------------------------------------------------- Drawing -- */

static void lp_geometry(void)
{
	int top = 62, dock_top = SH - DOCK_H - DOCK_UP;
	int bottom = dock_top - 46;
	lp.g.ch = (bottom - top) / LP_ROWS;
	lp.g.cw = MIN((int)(lp.g.ch * 1.3), (SW - 60) / LP_COLS);
	lp.g.icon = CLAMP((int)(lp.g.ch * .55) & ~1, 40, 128);
	lp.g.label_h = 18;
	lp.g.x0 = (SW - LP_COLS * lp.g.cw) / 2;
	lp.g.y0 = top + (bottom - top - LP_ROWS * lp.g.ch) / 2;
	lp.g.dots_y = dock_top - 24;
}

/* An icon at size px, scaled once with the good filter, on the X server (`like`). */
static void lp_draw_icon(cairo_t *cr, const char *name, double x, double y, int px)
{
	cairo_surface_t *s = icon_named(name ? name : "program");
	if (!s)
		s = icon_named("program");
	if (!s)
		return;
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, (double)px / ICON_SRC, (double)px / ICON_SRC);
	cairo_set_source_surface(cr, s, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	cairo_restore(cr);
	cairo_surface_destroy(s);
}

/* A folder's picture: a rounded square of light glass, its first nine programs in it. */
static void lp_draw_folder(cairo_t *cr, LpEntry *f, double x, double y, int px)
{
	rounded(cr, x + px * .06, y + px * .06, px * .88, px * .88, px * .2);
	cairo_set_source_rgba(cr, 1, 1, 1, .32);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, .35);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	int mini = (int)(px * .22);
	double gap = (px * .88 - 3 * mini) / 4;
	for (guint i = 0; i < f->kids->len && i < 9; i++) {
		LpEntry *k = f->kids->pdata[i];
		double mx = x + px * .06 + gap + (i % 3) * (mini + gap), my = y + px * .06 + gap + (i / 3) * (mini + gap);
		lp_draw_icon(cr, k->app ? k->app->icon : NULL, mx, my, mini);
	}
}

/* Where kept pictures go: the X server (a window of ours to make them like). */
static GdkWindow *lp_like(void)
{
	GtkWidget *w = lp.win ? lp.win : dock;
	return w && gtk_widget_get_realized(w) ? gtk_widget_get_window(w) : NULL;
}

/* The entry's icon and name, made once and kept on the X server: the icon at the size
 * shown (ARGB), the name as a mask (alpha only, drawn white over a soft shadow). About
 * 18 KB a program at the 12-inch's sizes. */
static void lp_cell(LpEntry *e)
{
	if (e->cell && e->cell_icon == lp.g.icon)
		return;
	GdkWindow *like = lp_like();
	if (!like)
		return;
	lp_uncell(e);
	int px = lp.g.icon;
	cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
	cairo_t *cr = cairo_create(img);
	if (e->kids)
		lp_draw_folder(cr, e, 0, 0, px);
	else
		lp_draw_icon(cr, e->app ? e->app->icon : NULL, 0, 0, px);
	cairo_destroy(cr);
	e->cell = gdk_window_create_similar_surface(like, CAIRO_CONTENT_COLOR_ALPHA, px, px);
	cr = cairo_create(e->cell);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(cr, img, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(img);

	PangoLayout *l = gtk_widget_create_pango_layout(lp.win ? lp.win : dock, e->name);
	PangoFontDescription *fd = pango_font_description_from_string("Inter Medium 9");
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	pango_layout_set_width(l, (lp.g.cw - 12) * PANGO_SCALE);
	pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	e->label_w = MAX(1, lw);
	e->label_h = MAX(1, lh);
	cairo_surface_t *mask = cairo_image_surface_create(CAIRO_FORMAT_A8, e->label_w, e->label_h);
	cr = cairo_create(mask);
	cairo_set_source_rgb(cr, 1, 1, 1);
	pango_cairo_show_layout(cr, l);
	cairo_destroy(cr);
	g_object_unref(l);
	e->label = gdk_window_create_similar_surface(like, CAIRO_CONTENT_ALPHA, e->label_w, e->label_h);
	cr = cairo_create(e->label);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(cr, mask, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(mask);
	e->cell_icon = px;
}

/* An entry drawn at x, y (its cell's top left), at alpha. */
static void lp_paint_entry(cairo_t *cr, LpEntry *e, double x, double y, double alpha)
{
	lp_cell(e);
	if (!e->cell)
		return;
	double ix = round(x + (lp.g.cw - lp.g.icon) / 2.0), iy = round(y);
	cairo_set_source_surface(cr, e->cell, ix, iy);
	if (alpha < 1)
		cairo_paint_with_alpha(cr, alpha);
	else
		cairo_paint(cr);
	double lx = round(x + (lp.g.cw - e->label_w) / 2.0), ly = round(y + lp.g.icon + 6);
	cairo_set_source_rgba(cr, 0, 0, 0, .35 * alpha);
	cairo_mask_surface(cr, e->label, lx, ly + 1);
	cairo_set_source_rgba(cr, 1, 1, 1, alpha);
	cairo_mask_surface(cr, e->label, lx, ly);
}

/* The wallpaper blurred and dimmed, made at a quarter size (kept until it changes). */
static void lp_make_small(void)
{
	if (lp.small && lp.small_of == wall)
		return;
	g_clear_pointer(&lp.small, cairo_surface_destroy);
	int w = MAX(1, SW / 4), h = MAX(1, SH / 4);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cairo_t *cr = cairo_create(s);
	if (wall) {
		cairo_scale(cr, (double)w / SW, (double)h / SH);
		cairo_set_source_surface(cr, wall, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	} else
		cairo_set_source_rgb(cr, .12, .15, .28);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_flush(s);
	guint32 *px = (guint32 *)cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s) / 4;
	guint32 *tmp = g_new(guint32, MAX(w, h));
	for (int pass = 0; pass < 3; pass++) {
		for (int j = 0; j < h; j++)
			blur_line(px + j * stride, tmp, w, 1, 5);
		for (int i = 0; i < w; i++)
			blur_line(px + i, tmp, h, stride, 5);
	}
	g_free(tmp);
	cairo_surface_mark_dirty(s);
	cr = cairo_create(s);
	cairo_set_source_rgba(cr, 0, 0, 0, .28);
	cairo_paint(cr);
	cairo_destroy(cr);
	lp.small = s;
	lp.small_of = wall;
}

/* The background at full size, kept on the X server until the wallpaper changes: made
 * by the warm-up, so opening only copies it. */
static void lp_make_back(void)
{
	lp_make_small();
	if (lp.back && lp.back_of == lp.small)
		return;
	GdkWindow *like = lp_like();
	if (!like)
		return;
	g_clear_pointer(&lp.back, cairo_surface_destroy);
	lp.back = gdk_window_create_similar_surface(like, CAIRO_CONTENT_COLOR, SW, SH);
	cairo_t *cr = cairo_create(lp.back);
	cairo_scale(cr, (double)SW / cairo_image_surface_get_width(lp.small), (double)SH / cairo_image_surface_get_height(lp.small));
	cairo_set_source_surface(cr, lp.small, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_paint(cr);
	cairo_destroy(cr);
	lp.back_of = lp.small;
}

/* (G4_SHELL_TIMING) What's kept on the X server: the pictures and the background. */
static void lp_kept_report(void)
{
	long bytes = lp.back ? 4L * SW * SH : 0;
	int pictures = 0;
	for (guint i = 0; lp.top && i < lp.top->len; i++) {
		LpEntry *t = lp.top->pdata[i];
		guint n = t->kids ? t->kids->len : 1;
		for (guint j = 0; j < n; j++) {
			LpEntry *e = t->kids ? t->kids->pdata[j] : t;
			if (e->cell)
				bytes += 4L * e->cell_icon * e->cell_icon, pictures++;
			if (e->label)
				bytes += (long)((e->label_w + 3) & ~3) * e->label_h;
		}
	}
	g_printerr("launchpad: kept on the X server: %d pictures and their names, and the background: %ld kB\n", pictures, bytes / 1024);
}

static void lp_cell_rect(int slot, double *x, double *y)
{
	*x = lp.g.x0 + (slot % LP_COLS) * lp.g.cw;
	*y = lp.g.y0 + (slot / LP_COLS) * lp.g.ch + 6;
}

static int lp_pages(void) { return lp.shown && lp.shown->len ? ((int)lp.shown->len + LP_PER - 1) / LP_PER : 1; }

/* What's in the page's places while dragging: the dragged one left out, and a gap
 * where it would go. */
static LpEntry *lp_at_slot(int page, int slot)
{
	if (!lp.shown)
		return NULL;
	int i = page * LP_PER + slot;
	if (!lp.dragging || lp.folder) {
		return i < (int)lp.shown->len ? lp.shown->pdata[i] : NULL;
	}
	/* Dragging: positions over the list without the dragged one, with the gap in it. */
	int gap = page == lp.page ? page * LP_PER + lp.gap : -1;
	if (i == gap)
		return NULL;
	int j = i > gap && gap >= 0 ? i - 1 : i, n = 0;
	for (guint k = 0; k < lp.shown->len; k++) {
		LpEntry *e = lp.shown->pdata[k];
		if (e == lp.drag)
			continue;
		if (n++ == j)
			return e;
	}
	return NULL;
}

static void lp_draw_page(cairo_t *cr, int page, double dx, double alpha, double zoom)
{
	double cx = SW / 2.0, cy = (lp.g.y0 + LP_ROWS * lp.g.ch / 2.0);
	for (int slot = 0; slot < LP_PER; slot++) {
		LpEntry *e = lp_at_slot(page, slot);
		if (!e)
			continue;
		double x, y;
		lp_cell_rect(slot, &x, &y);
		x += dx;
		if (zoom != 1) {
			x = cx + (x + lp.g.cw / 2.0 - cx) * zoom - lp.g.cw / 2.0;
			y = cy + (y + lp.g.ch / 2.0 - cy) * zoom - lp.g.ch / 2.0;
		}
		if (x + lp.g.cw < 0 || x > SW)
			continue;
		if (page == lp.page && slot == lp.sel && !lp.dragging) {
			rounded(cr, x + (lp.g.cw - lp.g.icon) / 2.0 - 8, y - 8, lp.g.icon + 16, lp.g.icon + 16, 14);
			cairo_set_source_rgba(cr, 1, 1, 1, .22 * alpha);
			cairo_fill(cr);
		}
		if (e == lp.target) {
			/* Resting on it: it opens up to take the other. */
			rounded(cr, x + (lp.g.cw - lp.g.icon) / 2.0 - 10, y - 10, lp.g.icon + 20, lp.g.icon + 20, 16);
			cairo_set_source_rgba(cr, 1, 1, 1, .30);
			cairo_fill(cr);
		}
		lp_paint_entry(cr, e, x, y, alpha);
	}
}

static void lp_folder_rect(double *x, double *y, double *w, double *h)
{
	int n = lp.folder ? (int)lp.folder->kids->len : 0;
	int cols = MIN(LP_FOLDER_COLS, MAX(n, 1)), rows = MIN(LP_FOLDER_ROWS, MAX(1, (n + LP_FOLDER_COLS - 1) / LP_FOLDER_COLS));
	cols = MAX(cols, 4);
	*w = cols * lp.g.cw + 40;
	*h = rows * lp.g.ch + 30;
	*x = (SW - *w) / 2;
	*y = MAX(lp.g.y0 + 50, (SH - DOCK_H - *h) / 2);
}

static int lp_folder_slot_at(double px, double py)
{
	double fx, fy, fw, fh;
	lp_folder_rect(&fx, &fy, &fw, &fh);
	if (px < fx + 20 || py < fy + 15 || px >= fx + fw - 20 || py >= fy + fh - 15)
		return -1;
	int col = (int)((px - fx - 20) / lp.g.cw), row = (int)((py - fy - 15) / lp.g.ch);
	if (col >= LP_FOLDER_COLS || row >= LP_FOLDER_ROWS)
		return -1;
	return lp.folder_scroll * LP_FOLDER_COLS + row * LP_FOLDER_COLS + col;
}

static void lp_draw_folder_panel(cairo_t *cr)
{
	double fx, fy, fw, fh;
	lp_folder_rect(&fx, &fy, &fw, &fh);
	/* The rest dimmed a little more; the panel's glass; its name above it. */
	cairo_set_source_rgba(cr, 0, 0, 0, .18);
	cairo_paint(cr);
	rounded(cr, fx, fy, fw, fh, 22);
	cairo_set_source_rgba(cr, 1, 1, 1, .20);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, .25);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	if (!lp.name_entry || !gtk_widget_get_visible(lp.name_entry)) {
		PangoLayout *l = gtk_widget_create_pango_layout(lp.win, lp.folder->name);
		PangoFontDescription *fd = pango_font_description_from_string("Inter Light 20");
		pango_layout_set_font_description(l, fd);
		pango_font_description_free(fd);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, (SW - lw) / 2.0, fy - lh - 12);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	for (guint i = lp.folder_scroll * LP_FOLDER_COLS; i < lp.folder->kids->len; i++) {
		int slot = i - lp.folder_scroll * LP_FOLDER_COLS;
		if (slot >= LP_FOLDER_COLS * LP_FOLDER_ROWS)
			break;
		LpEntry *e = lp.folder->kids->pdata[i];
		if (e == lp.drag && lp.dragging)
			continue;
		double x = fx + 20 + (slot % LP_FOLDER_COLS) * lp.g.cw, y = fy + 15 + (slot / LP_FOLDER_COLS) * lp.g.ch + 6;
		lp_paint_entry(cr, e, x, y, 1);
	}
}

static gboolean lp_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	if (lp.back) {
		cairo_set_source_surface(cr, lp.back, 0, 0);
		cairo_paint(cr);
	}
	double ease = 1 - pow(1 - lp.t, 3);
	double alpha = lp.anim_kind == LP_OPENING ? ease : 1, zoom = lp.anim_kind == LP_OPENING ? 1.10 - .10 * ease : 1;
	lp.drawn = TRUE;
	double dx = lp.slide * SW;
	/* (An open folder: the grid goes from behind it, as on the Mac.) */
	if (!lp.folder) {
		lp_draw_page(cr, lp.page, dx, alpha, zoom);
		if (lp.slide > 0.001)
			lp_draw_page(cr, lp.page - 1, dx - SW, alpha, zoom);
		else if (lp.slide < -0.001)
			lp_draw_page(cr, lp.page + 1, dx + SW, alpha, zoom);
	}
	/* The page dots. */
	int pages = lp_pages();
	if (pages > 1 && !lp.folder) {
		double x = SW / 2.0 - (pages - 1) * 8;
		for (int i = 0; i < pages; i++) {
			cairo_arc(cr, x + i * 16, lp.g.dots_y, 3.5, 0, 2 * G_PI);
			cairo_set_source_rgba(cr, 1, 1, 1, (i == lp.page ? .95 : .38) * alpha);
			cairo_fill(cr);
		}
	}
	if (lp.entry && !*gtk_entry_get_text(GTK_ENTRY(lp.entry))) {
		/* (GTK hides an entry's placeholder while it has the keyboard: drawn here, under it.) */
		PangoLayout *l = gtk_widget_create_pango_layout(lp.win, "Search");
		PangoFontDescription *fd = pango_font_description_from_string("Inter 9");
		pango_layout_set_font_description(l, fd);
		pango_font_description_free(fd);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		double cx = SW / 2.0 + 7, cy = 16 + 12;
		cairo_set_source_rgba(cr, 1, 1, 1, .72 * alpha);
		cairo_move_to(cr, cx - lw / 2.0, cy - lh / 2.0);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		magnifier(cr, cx - lw / 2.0 - 13, cy - .5, 3.4, 1.3);
	}
	if (lp.folder)
		lp_draw_folder_panel(cr);
	if (lp.dragging && lp.drag) {
		/* What's dragged, under the pointer. */
		lp_paint_entry(cr, lp.drag, lp.mx - lp.g.cw / 2.0, lp.my - lp.g.icon / 2.0, .9);
	}
	if (lp.timing && lp.frames++ == 0 && lp.asked_at)
		g_printerr("launchpad: first frame %.1f ms after it was asked for\n", (g_get_monotonic_time() - lp.asked_at) / 1000.0);
	return FALSE;
}

/* ------------------------------------------------------------- Animation -- */

/* How the compositor is to draw it (opacity 0-1, size about the middle). */
static void lp_look(double opacity, double zoom)
{
	GdkWindow *gw = lp.win ? gtk_widget_get_window(lp.win) : NULL;
	if (!gw)
		return;
	unsigned long o = (unsigned long)(CLAMP(opacity, 0, 1) * 4294967295.0), z = (unsigned long)(zoom * 65536 + .5);
	XChangeProperty(dpy, GDK_WINDOW_XID(gw), atom("_NET_WM_WINDOW_OPACITY"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&o, 1);
	XChangeProperty(dpy, GDK_WINDOW_XID(gw), atom("_G4_WINDOW_ZOOM"), XA_CARDINAL, 32, PropModeReplace, (unsigned char *)&z, 1);
	XFlush(dpy);
}

static void lp_close_now(void);

static gboolean lp_tick(gpointer u)
{
	(void)u;
	double ms = (g_get_monotonic_time() - lp.anim_start) / 1000.0;
	if (lp.anim_kind == LP_FADING_IN || lp.anim_kind == LP_FADING_OUT) {
		/* The compositor's frames, each a little more (or less) of it: nothing drawn here. */
		gboolean in = lp.anim_kind == LP_FADING_IN;
		if (in && !lp.drawn) {
			lp.anim_start = g_get_monotonic_time();   /* (from its first frame, not before) */
			return G_SOURCE_CONTINUE;
		}
		double k = MIN(1, ms / (in ? 220.0 : 170.0)), e = in ? 1 - pow(1 - k, 3) : k * k;
		if (in)
			lp_look(e, 1.10 - .10 * e);
		else
			lp_look(1 - e, 1 + .07 * e);
		if (k < 1)
			return G_SOURCE_CONTINUE;
		lp.anim = 0;
		lp.anim_kind = 0;
		if (lp.timing && in)
			g_printerr("launchpad: faded in %.1f ms after it was asked for\n", (g_get_monotonic_time() - lp.asked_at) / 1000.0);
		if (!in)
			lp_close_now();
		return G_SOURCE_REMOVE;
	}
	if (lp.anim_kind == LP_OPENING) {
		lp.t = MIN(1, ms / 220.0);
	} else if (lp.anim_kind == LP_SLIDING) {
		/* From where it was to 0, easing out. */
		static double from;
		if (ms < 1)
			from = lp.slide;
		double k = MIN(1, ms / 220.0);
		lp.slide = from * pow(1 - k, 3);
		if (k >= 1)
			lp.slide = 0;
	}
	gtk_widget_queue_draw(lp.win);
	gboolean done = lp.anim_kind == LP_OPENING ? lp.t >= 1 : lp.slide == 0;
	if (done) {
		if (lp.timing && lp.anim_kind == LP_OPENING) {
			g_printerr("launchpad: opened in %.1f ms, %d frames\n", (g_get_monotonic_time() - lp.asked_at) / 1000.0, lp.frames);
			lp_kept_report();
		}
		lp.anim = 0;
		lp.anim_kind = 0;
		lp.t = 1;
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

static void lp_animate(int kind)
{
	lp.anim_kind = kind;
	lp.anim_start = g_get_monotonic_time();
	if (!lp.anim)
		lp.anim = g_timeout_add(33, lp_tick, NULL);
	lp_tick(NULL);
}

static void lp_go_page(int page)
{
	int pages = lp_pages();
	page = CLAMP(page, 0, pages - 1);
	if (page == lp.page) {
		if (lp.slide != 0)
			lp_animate(LP_SLIDING);
		return;
	}
	lp.slide += page > lp.page ? 1 : -1;
	lp.page = page;
	lp.sel = -1;
	lp_animate(LP_SLIDING);
}

/* --------------------------------------------------------------- Opening -- */

static void lp_launch(LpEntry *e)
{
	if (!e || !e->app)
		return;
	run(e->app->cmd);
	lp_close();
}

static void lp_set_shown(void)
{
	const char *q = lp.entry ? gtk_entry_get_text(GTK_ENTRY(lp.entry)) : "";
	g_autofree char *low = g_ascii_strdown(q, -1);
	g_strstrip(low);
	if (lp.shown && lp.shown != lp.top)
		g_ptr_array_unref(lp.shown);
	if (!*low) {
		lp.shown = lp.top;
		return;
	}
	/* Searching: every program (folders' too) whose name has it, best first: the whole
	 * text, or else each of its words somewhere in the name ("sample 3"). */
	g_auto(GStrv) words = g_strsplit(low, " ", -1);
	GPtrArray *found = g_ptr_array_new();
	for (int pass = 3; pass >= 0; pass--)
		for (guint i = 0; i < lp.top->len; i++) {
			LpEntry *e = lp.top->pdata[i];
			guint n = e->kids ? e->kids->len : 1;
			for (guint j = 0; j < n; j++) {
				LpEntry *p = e->kids ? e->kids->pdata[j] : e;
				int sc = name_score(p->name, low);
				if (!sc && name_has(p->name, words))
					sc = 0;
				else if (!sc)
					continue;
				if (sc == pass)
					g_ptr_array_add(found, p);
			}
		}
	lp.shown = found;
}

static void lp_caret(void)
{
	GtkStyleContext *c = gtk_widget_get_style_context(lp.entry);
	if (*gtk_entry_get_text(GTK_ENTRY(lp.entry)))
		gtk_style_context_remove_class(c, "g4-lp-empty");
	else
		gtk_style_context_add_class(c, "g4-lp-empty");
}

static void lp_changed(GtkEditable *ed, gpointer u)
{
	(void)ed; (void)u;
	lp_caret();
	lp_set_shown();
	lp.page = 0;
	lp.slide = 0;
	lp.sel = *gtk_entry_get_text(GTK_ENTRY(lp.entry)) && lp.shown->len ? 0 : -1;
	gtk_widget_queue_draw(lp.win);
}

static int lp_slot_at(double x, double y, gboolean icon_only)
{
	if (x < lp.g.x0 || y < lp.g.y0 || x >= lp.g.x0 + LP_COLS * lp.g.cw || y >= lp.g.y0 + LP_ROWS * lp.g.ch)
		return -1;
	int col = (int)((x - lp.g.x0) / lp.g.cw), row = (int)((y - lp.g.y0) / lp.g.ch);
	if (icon_only) {
		double cx, cy;
		lp_cell_rect(row * LP_COLS + col, &cx, &cy);
		double ix = cx + (lp.g.cw - lp.g.icon) / 2.0;
		if (x < ix - 6 || x > ix + lp.g.icon + 6 || y < cy - 6 || y > cy + lp.g.icon + lp.g.label_h + 8)
			return -1;
	}
	return row * LP_COLS + col;
}

static void lp_end_drag(gboolean drop);

/* Put away: faded out by the compositor, then gone; at once without one. */
static void lp_close(void)
{
	if (!lp.win || lp.closing)
		return;
	if (!lp.faded) {
		lp_close_now();
		return;
	}
	if (lp.dragging)
		lp_end_drag(FALSE);
	if (lp.target_timer)
		g_source_remove(lp.target_timer);
	if (lp.edge_timer)
		g_source_remove(lp.edge_timer);
	lp.target_timer = lp.edge_timer = 0;
	/* Clicks go through to what's under it as it fades, and the keyboard back. */
	lp.closing = TRUE;
	grab_release();
	cairo_region_t *none = cairo_region_create();
	gdk_window_input_shape_combine_region(gtk_widget_get_window(lp.win), none, 0, 0);
	cairo_region_destroy(none);
	dock_still = FALSE;
	if (lp.anim)
		g_source_remove(lp.anim);
	lp.anim = 0;
	lp.anim_kind = LP_FADING_OUT;
	lp.anim_start = g_get_monotonic_time();
	lp.anim = g_timeout_add(33, lp_tick, NULL);
}

static void lp_close_now(void)
{
	if (!lp.win)
		return;
	if (lp.dragging)
		lp_end_drag(FALSE);
	if (lp.anim)
		g_source_remove(lp.anim);
	lp.anim = 0;
	lp.anim_kind = 0;
	gboolean released = lp.closing;     /* (let go of as it began to fade) */
	lp.closing = lp.faded = lp.drawn = FALSE;
	if (lp.target_timer)
		g_source_remove(lp.target_timer);
	if (lp.edge_timer)
		g_source_remove(lp.edge_timer);
	lp.target_timer = lp.edge_timer = 0;
	if (!released)
		grab_release();
	gtk_widget_destroy(lp.win);
	lp.win = lp.entry = lp.fixed = lp.name_entry = NULL;
	if (lp.shown && lp.shown != lp.top)
		g_ptr_array_unref(lp.shown);
	lp.shown = NULL;
	lp.folder = NULL;
	lp.pressed = lp.dragging = lp.swiping = FALSE;
	dock_still = FALSE;
}

/* ------------------------------------------------------------- Folders -- */

static void lp_name_done(void)
{
	if (!lp.name_entry || !gtk_widget_get_visible(lp.name_entry) || !lp.folder)
		return;
	const char *t = gtk_entry_get_text(GTK_ENTRY(lp.name_entry));
	if (*t && strcmp(t, lp.folder->name)) {
		g_free(lp.folder->name);
		lp.folder->name = g_strdup(t);
		lp_uncell(lp.folder);
		lp_save();
	}
	gtk_widget_hide(lp.name_entry);
	gtk_widget_grab_focus(lp.entry);
	gtk_widget_queue_draw(lp.win);
}

static void lp_on_name(GtkEntry *e, gpointer u) { (void)e; (void)u; lp_name_done(); }

static void lp_edit_name(void)
{
	double fx, fy, fw, fh;
	lp_folder_rect(&fx, &fy, &fw, &fh);
	if (!lp.name_entry) {
		lp.name_entry = gtk_entry_new();
		gtk_entry_set_alignment(GTK_ENTRY(lp.name_entry), .5);
		gtk_widget_set_size_request(lp.name_entry, 300, -1);
		gtk_style_context_add_class(gtk_widget_get_style_context(lp.name_entry), "g4-lp-name");
		g_signal_connect(lp.name_entry, "activate", G_CALLBACK(lp_on_name), NULL);
		gtk_fixed_put(GTK_FIXED(lp.fixed), lp.name_entry, 0, 0);
	}
	gtk_entry_set_text(GTK_ENTRY(lp.name_entry), lp.folder->name);
	gtk_fixed_move(GTK_FIXED(lp.fixed), lp.name_entry, (SW - 300) / 2, (int)fy - 46);
	gtk_widget_show(lp.name_entry);
	gtk_widget_grab_focus(lp.name_entry);
	gtk_editable_select_region(GTK_EDITABLE(lp.name_entry), 0, -1);
	gtk_widget_queue_draw(lp.win);
}

static void lp_close_folder(void)
{
	lp_name_done();
	lp.folder = NULL;
	gtk_widget_queue_draw(lp.win);
}

/* A folder left with one program (or none) goes, the program in its place. */
static void lp_tidy_folder(LpEntry *f)
{
	guint at;
	if (!f || !f->kids || f->kids->len > 1 || !g_ptr_array_find(lp.top, f, &at))
		return;
	if (f->kids->len == 1) {
		LpEntry *only = g_ptr_array_steal_index(f->kids, 0);
		lp.top->pdata[at] = only;
		lp_entry_free(f);
	} else
		g_ptr_array_remove_index(lp.top, at);
	if (lp.folder == f)
		lp.folder = NULL;
}

/* ----------------------------------------------------------- Rearranging -- */

static gboolean lp_target_ready(gpointer u)
{
	LpEntry *e = u;
	lp.target_timer = 0;
	if (lp.dragging && e != lp.drag)
		lp.target = e;
	gtk_widget_queue_draw(lp.win);
	return G_SOURCE_REMOVE;
}

static gboolean lp_edge_flip(gpointer u)
{
	(void)u;
	lp.edge_timer = 0;
	if (!lp.dragging)
		return G_SOURCE_REMOVE;
	int to = lp.page + lp.edge_dir;
	int pages = MAX(lp_pages(), (int)(lp.top->len) / LP_PER + 1);
	if (to >= 0 && to < pages) {
		lp.slide += lp.edge_dir;
		lp.page = to;
		lp_animate(LP_SLIDING);
		/* Another flip if it's still held at the edge. */
		lp.edge_timer = g_timeout_add(900, lp_edge_flip, NULL);
	}
	return G_SOURCE_REMOVE;
}

static void lp_drag_move(void)
{
	if (lp.folder) {
		/* Out of the panel: out of the folder, onto the grid. */
		double fx, fy, fw, fh;
		lp_folder_rect(&fx, &fy, &fw, &fh);
		if (lp.mx < fx || lp.my < fy || lp.mx > fx + fw || lp.my > fy + fh) {
			LpEntry *f = lp.folder;
			guint at;
			if (g_ptr_array_find(f->kids, lp.drag, &at)) {
				g_ptr_array_steal_index(f->kids, at);
				guint fat = 0;
				g_ptr_array_find(lp.top, f, &fat);
				g_ptr_array_insert(lp.top, fat + 1, lp.drag);
				lp_uncell(f);
				lp.drag_from_folder = f;
			}
			lp_close_folder();
			lp_tidy_folder(f);
			lp_set_shown();
		}
		gtk_widget_queue_draw(lp.win);
		return;
	}
	/* The place under the pointer. On an icon's middle: a folder in the making. On its
	 * left or right: the gap opens before or after it (so the icon being aimed at stays
	 * where it is, as on the Mac, rather than moving out from under the pointer). */
	int slot = lp_slot_at(lp.mx, lp.my, FALSE);
	LpEntry *under = NULL;
	LpEntry *there = slot >= 0 ? lp_at_slot(lp.page, slot) : NULL;
	if (there) {
		double cx, cy;
		lp_cell_rect(slot, &cx, &cy);
		double ix = cx + (lp.g.cw - lp.g.icon) / 2.0;
		gboolean middle = lp.mx > ix + lp.g.icon * .2 && lp.mx < ix + lp.g.icon * .8 && lp.my > cy + lp.g.icon * .1 &&
				  lp.my < cy + lp.g.icon * .9;
		if (middle && there != lp.drag && !lp.drag->kids)
			under = there;
		else if (!middle) {
			/* Its place among the rest (the dragged one left out); before or after it. */
			int abs_slot = lp.page * LP_PER + slot, gap = lp.page * LP_PER + lp.gap;
			int j = abs_slot > gap ? abs_slot - 1 : abs_slot;
			int want = lp.mx < cx + lp.g.cw / 2.0 ? j : j + 1;
			int count = 0;
			for (guint k = 0; k < lp.top->len; k++)
				count += lp.top->pdata[k] != lp.drag;
			want = CLAMP(want, lp.page * LP_PER, MIN(lp.page * LP_PER + LP_PER - 1, count));
			lp.gap = want - lp.page * LP_PER;
		}
	} else if (slot >= 0 && slot != lp.gap) {
		/* Past the last: at the end of the page's programs. */
		int count = 0;
		for (guint k = 0; k < lp.top->len; k++)
			count += lp.top->pdata[k] != lp.drag;
		lp.gap = CLAMP(MIN(slot, count - lp.page * LP_PER), 0, LP_PER - 1);
	}
	if (under != lp.target && !(lp.target_timer && under)) {
		lp.target = NULL;
		if (lp.target_timer)
			g_source_remove(lp.target_timer);
		lp.target_timer = under ? g_timeout_add(350, lp_target_ready, under) : 0;
	}
	/* Held at the screen's edge: the next page. */
	int dir = lp.mx < 30 ? -1 : lp.mx > SW - 30 ? 1 : 0;
	if (dir != lp.edge_dir || !dir) {
		if (lp.edge_timer)
			g_source_remove(lp.edge_timer);
		lp.edge_timer = dir ? g_timeout_add(600, lp_edge_flip, NULL) : 0;
		lp.edge_dir = dir;
	}
	gtk_widget_queue_draw(lp.win);
}

static void lp_end_drag(gboolean drop)
{
	if (lp.target_timer)
		g_source_remove(lp.target_timer);
	if (lp.edge_timer)
		g_source_remove(lp.edge_timer);
	lp.target_timer = lp.edge_timer = 0;
	lp.edge_dir = 0;
	LpEntry *d = lp.drag;
	if (drop && d && lp.folder) {
		/* Moved within the folder. */
		int slot = lp_folder_slot_at(lp.mx, lp.my);
		guint at;
		if (slot >= 0 && g_ptr_array_find(lp.folder->kids, d, &at)) {
			g_ptr_array_steal_index(lp.folder->kids, at);
			g_ptr_array_insert(lp.folder->kids, MIN((guint)slot, lp.folder->kids->len), d);
			lp_uncell(lp.folder);
			lp_save();
		}
	} else if (drop && d) {
		guint at;
		g_ptr_array_find(lp.top, d, &at);
		if (lp.target && lp.target != d) {
			/* Onto another: into its folder, or a folder of the two. */
			LpEntry *t = lp.target;
			g_ptr_array_steal_index(lp.top, at);
			if (t->kids) {
				g_ptr_array_add(t->kids, d);
				lp_uncell(t);
			} else {
				guint tat;
				g_ptr_array_find(lp.top, t, &tat);
				g_autofree char *name = lp_folder_name(t, d);
				LpEntry *f = lp_folder_new(name);
				lp.top->pdata[tat] = f;
				g_ptr_array_add(f->kids, t);
				g_ptr_array_add(f->kids, d);
			}
		} else {
			g_ptr_array_steal_index(lp.top, at);
			guint to = MIN((guint)(lp.page * LP_PER + lp.gap), lp.top->len);
			g_ptr_array_insert(lp.top, to, d);
		}
		lp_set_shown();
		lp_save();
	}
	if (lp.drag_from_folder)
		lp_save();
	lp.drag_from_folder = NULL;
	lp.dragging = FALSE;
	lp.drag = NULL;
	lp.target = NULL;
	gtk_widget_queue_draw(lp.win);
}

/* --------------------------------------------------------------- Events -- */

static gboolean lp_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (lp.closing)
		return TRUE;
	if (e->type != GDK_BUTTON_PRESS || e->button != 1)
		return e->button == 3;
	lp.pressed = TRUE;
	lp.dragging = lp.swiping = FALSE;
	lp.px = lp.mx = e->x;
	lp.py = lp.my = e->y;
	lp_name_done();
	return TRUE;
}

static gboolean lp_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)w; (void)u;
	if (lp.closing)
		return TRUE;
	lp.mx = e->x;
	lp.my = e->y;
	if (!lp.pressed)
		return TRUE;
	double dx = e->x - lp.px, dy = e->y - lp.py;
	if (!lp.dragging && !lp.swiping && dx * dx + dy * dy > 64) {
		LpEntry *e0 = NULL;
		if (lp.folder) {
			int s = lp_folder_slot_at(lp.px, lp.py);
			e0 = s >= 0 && s < (int)lp.folder->kids->len ? lp.folder->kids->pdata[s] : NULL;
		} else if (lp.shown == lp.top) {
			int s = lp_slot_at(lp.px, lp.py, TRUE);
			e0 = s >= 0 ? lp_at_slot(lp.page, s) : NULL;
		}
		if (e0) {
			lp.dragging = TRUE;
			lp.drag = e0;
			guint at;
			lp.gap = !lp.folder && g_ptr_array_find(lp.top, e0, &at) ? (int)at - lp.page * LP_PER : 0;
		} else if (!lp.folder)
			lp.swiping = TRUE;
	}
	if (lp.dragging)
		lp_drag_move();
	else if (lp.swiping) {
		/* The page follows the pointer (a little stiffly at the ends). */
		int pages = lp_pages();
		double s = dx / SW;
		if ((lp.page == 0 && s > 0) || (lp.page == pages - 1 && s < 0))
			s /= 3;
		lp.slide = s;
		gtk_widget_queue_draw(lp.win);
	}
	return TRUE;
}

static gboolean lp_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (lp.closing)
		return TRUE;
	if (e->button != 1 || !lp.pressed)
		return TRUE;
	lp.pressed = FALSE;
	if (lp.dragging) {
		lp_end_drag(TRUE);
		return TRUE;
	}
	if (lp.swiping) {
		lp.swiping = FALSE;
		if (lp.slide < -.15)
			lp_go_page(lp.page + 1);
		else if (lp.slide > .15)
			lp_go_page(lp.page - 1);
		else
			lp_animate(LP_SLIDING);
		return TRUE;
	}
	if (lp.folder) {
		double fx, fy, fw, fh;
		lp_folder_rect(&fx, &fy, &fw, &fh);
		if (e->y >= fy - 50 && e->y < fy && e->x > SW / 2.0 - 160 && e->x < SW / 2.0 + 160) {
			lp_edit_name();          /* its name: to change it */
			return TRUE;
		}
		int s = lp_folder_slot_at(e->x, e->y);
		if (s >= 0 && s < (int)lp.folder->kids->len)
			lp_launch(lp.folder->kids->pdata[s]);
		else if (e->x < fx || e->y < fy || e->x > fx + fw || e->y > fy + fh)
			lp_close_folder();
		return TRUE;
	}
	/* The page dots. */
	int pages = lp_pages();
	if (pages > 1 && fabs(e->y - lp.g.dots_y) < 10) {
		double x0 = SW / 2.0 - (pages - 1) * 8;
		int i = (int)lround((e->x - x0) / 16);
		if (i >= 0 && i < pages && fabs(e->x - (x0 + i * 16)) < 8) {
			lp_go_page(i);
			return TRUE;
		}
	}
	int s = lp_slot_at(e->x, e->y, TRUE);
	LpEntry *en = s >= 0 ? lp_at_slot(lp.page, s) : NULL;
	if (!en) {
		lp_close();                  /* the empty space: away */
		return TRUE;
	}
	if (en->kids) {
		lp.folder = en;
		lp.folder_scroll = 0;
		gtk_widget_queue_draw(lp.win);
	} else
		lp_launch(en);
	return TRUE;
}

static gboolean lp_scroll(GtkWidget *w, GdkEventScroll *e, gpointer u)
{
	(void)w; (void)u;
	if (lp.closing)
		return TRUE;
	static double acc;
	static gint64 last;
	gint64 now = g_get_monotonic_time();
	double d = 0;
	if (e->direction == GDK_SCROLL_SMOOTH)
		d = fabs(e->delta_x) > fabs(e->delta_y) ? e->delta_x : e->delta_y;
	else
		d = e->direction == GDK_SCROLL_DOWN || e->direction == GDK_SCROLL_RIGHT ? 1 : -1;
	if (lp.folder) {
		int rows = ((int)lp.folder->kids->len + LP_FOLDER_COLS - 1) / LP_FOLDER_COLS;
		lp.folder_scroll = CLAMP(lp.folder_scroll + (d > 0 ? 1 : -1), 0, MAX(0, rows - LP_FOLDER_ROWS));
		gtk_widget_queue_draw(lp.win);
		return TRUE;
	}
	/* One page a flick: what a wheel or a trackpad sends, gathered, once in a while. */
	if (now - last > 400000)
		acc = 0;
	acc += d;
	if (fabs(acc) >= 1 && now - last > 250000) {
		lp_go_page(lp.page + (acc > 0 ? 1 : -1));
		acc = 0;
		last = now;
	}
	return TRUE;
}

static void lp_move_sel(int dc, int dr)
{
	int n = (int)lp.shown->len - lp.page * LP_PER;
	if (n <= 0)
		return;
	if (lp.sel < 0) {
		lp.sel = 0;
		gtk_widget_queue_draw(lp.win);
		return;
	}
	int col = lp.sel % LP_COLS + dc, row = lp.sel / LP_COLS + dr;
	if (col < 0 && lp.page > 0) {
		lp_go_page(lp.page - 1);
		lp.sel = row * LP_COLS + LP_COLS - 1;
		return;
	}
	if (col >= LP_COLS && lp.page < lp_pages() - 1) {
		lp_go_page(lp.page + 1);
		lp.sel = MIN(row * LP_COLS, (int)lp.shown->len - lp.page * LP_PER - 1);
		return;
	}
	col = CLAMP(col, 0, LP_COLS - 1);
	row = CLAMP(row, 0, LP_ROWS - 1);
	int s = row * LP_COLS + col;
	if (s < MIN(n, LP_PER))
		lp.sel = s;
	gtk_widget_queue_draw(lp.win);
}

static gboolean lp_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	if (lp.closing)
		return TRUE;
	if (lp.name_entry && gtk_widget_has_focus(lp.name_entry)) {
		if (e->keyval == GDK_KEY_Escape) {
			gtk_widget_hide(lp.name_entry);
			gtk_widget_grab_focus(lp.entry);
			gtk_widget_queue_draw(lp.win);
			return TRUE;
		}
		return FALSE;            /* the name's own typing */
	}
	switch (e->keyval) {
	case GDK_KEY_Escape:
		if (lp.folder)
			lp_close_folder();
		else if (*gtk_entry_get_text(GTK_ENTRY(lp.entry)))
			gtk_entry_set_text(GTK_ENTRY(lp.entry), "");
		else
			lp_close();
		return TRUE;
	case GDK_KEY_F4:
		lp_close();
		return TRUE;
	case GDK_KEY_Left: lp_move_sel(-1, 0); return TRUE;
	case GDK_KEY_Right: lp_move_sel(1, 0); return TRUE;
	case GDK_KEY_Up: lp_move_sel(0, -1); return TRUE;
	case GDK_KEY_Down: lp_move_sel(0, 1); return TRUE;
	case GDK_KEY_Page_Up: lp_go_page(lp.page - 1); return TRUE;
	case GDK_KEY_Page_Down: lp_go_page(lp.page + 1); return TRUE;
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter: {
		int i = lp.page * LP_PER + MAX(lp.sel, 0);
		LpEntry *en = i < (int)lp.shown->len ? lp.shown->pdata[i] : NULL;
		if (en && en->kids) {
			lp.folder = en;
			gtk_widget_queue_draw(lp.win);
		} else
			lp_launch(en);
		return TRUE;
	}
	}
	return FALSE;                    /* typing: into the search */
}

/* The Dock's bar, cut out of the window, so the real Dock shows (and works) through it:
 * exactly where the Dock is drawn (its shape; with the compositor, which draws it see-
 * through over its whole window, where it takes clicks), whatever its style. */
static void lp_shape(void)
{
	cairo_rectangle_int_t all = {0, 0, SW, SH};
	cairo_region_t *reg = cairo_region_create_rectangle(&all);
	if (dock && gtk_widget_get_realized(dock)) {
		GdkWindow *dw = gtk_widget_get_window(dock);
		int x, y;
		gdk_window_get_origin(dw, &x, &y);
		GdkRectangle r = {x - MX, y - MY, gdk_window_get_width(dw), gdk_window_get_height(dw)};
		int kind = gdk_screen_is_composited(gdk_screen_get_default()) ? ShapeInput : ShapeBounding;
		cairo_region_t *bar = shape_region(GDK_WINDOW_XID(dw), kind, &r);
		cairo_region_subtract(reg, bar);
		cairo_region_destroy(bar);
	}
	gdk_window_shape_combine_region(gtk_widget_get_window(lp.win), reg, 0, 0);
	cairo_region_destroy(reg);
}

/* The search field, as Catalina's: a small rounded one of frosted glass, white text. */
static const char *LP_CSS =
	".g4-lp entry { background: rgba(255,255,255,.20); border: 1px solid rgba(255,255,255,.28); border-radius: 6px;"
	"  color: #fff; caret-color: #fff; font-family: Inter; font-size: 12px; min-height: 22px; padding: 0 6px;"
	"  box-shadow: none; outline: none; }"
	".g4-lp entry image { color: rgba(255,255,255,.75); }"
	".g4-lp entry selection { background: rgba(255,255,255,.35); color: #fff; }"
	".g4-lp entry.g4-lp-empty { caret-color: transparent; }"
	".g4-lp entry.g4-lp-name { background: rgba(0,0,0,.25); font-size: 20px; font-weight: 300; min-height: 34px; }";

static void launchpad_open(void)
{
	gint64 asked = g_get_monotonic_time();
	static gboolean styled;
	if (!styled) {
		GtkCssProvider *css = gtk_css_provider_new();
		gtk_css_provider_load_from_data(css, LP_CSS, -1, NULL);
		gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
							  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
		styled = TRUE;
	}
	lp.timing = g_getenv("G4_SHELL_TIMING") != NULL;
	if (lp.win)
		lp_close_now();          /* (still fading out: gone at once, and open again) */
	pick_close();
	if (sr.win)
		sr_close();
	lp.win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_style_context_add_class(gtk_widget_get_style_context(lp.win), "g4-lp");
	gtk_widget_set_app_paintable(lp.win, TRUE);
	gtk_window_move(GTK_WINDOW(lp.win), MX, MY);     /* (the main display) */
	gtk_window_set_default_size(GTK_WINDOW(lp.win), SW, SH);
	gtk_widget_set_size_request(lp.win, SW, SH);
	gtk_widget_add_events(lp.win, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
					      GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK | GDK_KEY_PRESS_MASK);
	g_signal_connect(lp.win, "draw", G_CALLBACK(lp_draw), NULL);
	g_signal_connect(lp.win, "button-press-event", G_CALLBACK(lp_press), NULL);
	g_signal_connect(lp.win, "button-release-event", G_CALLBACK(lp_release), NULL);
	g_signal_connect(lp.win, "motion-notify-event", G_CALLBACK(lp_motion), NULL);
	g_signal_connect(lp.win, "scroll-event", G_CALLBACK(lp_scroll), NULL);
	g_signal_connect(lp.win, "key-press-event", G_CALLBACK(lp_key), NULL);
	lp.fixed = gtk_fixed_new();
	gtk_container_add(GTK_CONTAINER(lp.win), lp.fixed);
	lp.entry = gtk_entry_new();
	gtk_entry_set_alignment(GTK_ENTRY(lp.entry), .5);
	gtk_widget_set_size_request(lp.entry, 220, -1);
	g_signal_connect(lp.entry, "changed", G_CALLBACK(lp_changed), NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(lp.entry), "g4-lp-empty");
	gtk_fixed_put(GTK_FIXED(lp.fixed), lp.entry, (SW - 220) / 2, 16);
	gtk_widget_realize(lp.win);
	/* With the compositor: drawn once, faded and zoomed in by it (lp_look), and never set
	 * aside as a full-screen game would be (that made closing redraw the whole desktop). */
	lp.faded = gdk_screen_is_composited(gdk_screen_get_default()) && !g_getenv("G4_LAUNCHPAD_DRAWN");
	lp.drawn = lp.closing = FALSE;
	if (lp.faded) {
		long never = 2;
		XChangeProperty(dpy, GDK_WINDOW_XID(gtk_widget_get_window(lp.win)), atom("_NET_WM_BYPASS_COMPOSITOR"), XA_CARDINAL, 32,
				PropModeReplace, (unsigned char *)&never, 1);
		lp_look(0, 1.10);
	}
	gint64 t0 = g_get_monotonic_time();
	lp_geometry();
	lp_build();
	gint64 t1 = g_get_monotonic_time();
	lp.shown = lp.top;
	lp.page = 0;
	lp.sel = -1;
	lp.slide = 0;
	lp.folder = NULL;
	/* The background: the kept blur, scaled up (once per wallpaper) on the X server. */
	lp_make_back();
	gint64 t2 = g_get_monotonic_time();
	/* The first page's cells now (the others as they're needed). */
	int made = 0;
	for (int s = 0; s < LP_PER && s < (int)lp.top->len; s++) {
		LpEntry *e = lp.top->pdata[s];
		made += !e->cell || e->cell_icon != lp.g.icon;
		lp_cell(e);
	}
	if (lp.warm)
		g_source_remove(lp.warm);    /* (open: what's left is made as it's shown) */
	lp.warm = 0;
	gint64 t3 = g_get_monotonic_time();
	if (lp.timing)
		g_printerr("launchpad: window %.1f ms, programs %.1f ms, background %.1f ms, %d icons made %.1f ms\n",
			   (t0 - asked) / 1000.0, (t1 - t0) / 1000.0, (t2 - t1) / 1000.0, made, (t3 - t2) / 1000.0);
	lp_shape();
	dock_still = TRUE;
	gtk_widget_show_all(lp.win);
	grab_hold(lp.win, NULL, TRUE);
	gtk_widget_grab_focus(lp.entry);
	lp.asked_at = asked;
	lp.frames = 0;
	if (lp.faded) {
		lp.t = 1;
		lp.anim_kind = LP_FADING_IN;
		lp.anim_start = g_get_monotonic_time();
		if (!lp.anim)
			lp.anim = g_timeout_add(33, lp_tick, NULL);
	} else {
		lp.t = 0;
		lp_animate(LP_OPENING);
		lp.anim_start = asked;           /* (timed from the press: a slow start doesn't make it longer) */
	}
	if (lp.timing)
		g_printerr("launchpad: ready to draw %.1f ms after it was asked for (%u programs and folders)\n",
			   (g_get_monotonic_time() - asked) / 1000.0, lp.top->len);
}

static void launchpad_hide(void) { lp_close(); }

/* The warm-up: a minute after login, everything Launchpad shows is made ahead (the
 * programs' list, their icons and names, the blurred wallpaper), one icon every 40 ms
 * so the G4 stays free for whatever else is going on; then nothing runs. Without it the
 * first opening would make them all at once: over a second on a 1 GHz G4. */
static gboolean lp_warm_step(gpointer u)
{
	(void)u;
	if (lp.win || !lp.top) {
		lp.warm = 0;
		return G_SOURCE_REMOVE;
	}
	for (guint i = 0; i < lp.top->len; i++) {
		LpEntry *e = lp.top->pdata[i];
		if (!e->cell || e->cell_icon != lp.g.icon) {
			lp_cell(e);
			return G_SOURCE_CONTINUE;
		}
	}
	lp.warm = 0;
	return G_SOURCE_REMOVE;
}

static gboolean lp_warm_start(gpointer u)
{
	(void)u;
	lp.warm_at = 0;
	if (lp.win || !lp_like())
		return G_SOURCE_REMOVE;
	lp_geometry();
	lp_build();
	lp_make_back();
	if (!lp.warm)
		lp.warm = g_timeout_add_full(G_PRIORITY_LOW, 40, lp_warm_step, NULL, NULL);
	return G_SOURCE_REMOVE;
}

static void launchpad_warm_later(void)
{
	const char *at = g_getenv("G4_LAUNCHPAD_WARM");   /* (seconds: tests) */
	lp.warm_at = g_timeout_add_seconds(at ? atoi(at) : 60, lp_warm_start, NULL);
}

/* The screen changed size (a game, a projector): put away, and its pictures, made for
 * the old size, let go (the icons and names, the blurred background): made again when it
 * next opens, and ahead of that a minute on, if the screen is back at its size at login
 * (not while a game has it smaller: that minute's work would be the game's). */
static void launchpad_screen_changed(gboolean home_size)
{
	launchpad_hide();
	if (lp.warm)
		g_source_remove(lp.warm);
	if (lp.warm_at)
		g_source_remove(lp.warm_at);
	lp.warm = lp.warm_at = 0;
	for (guint i = 0; lp.top && i < lp.top->len; i++) {
		LpEntry *t = lp.top->pdata[i];
		lp_uncell(t);
		for (guint j = 0; t->kids && j < t->kids->len; j++)
			lp_uncell(t->kids->pdata[j]);
	}
	g_clear_pointer(&lp.back, cairo_surface_destroy);
	g_clear_pointer(&lp.small, cairo_surface_destroy);
	lp.back_of = lp.small_of = NULL;
	if (home_size)
		launchpad_warm_later();
}

static void launchpad_toggle(void)
{
	if (lp.win && !lp.closing)
		lp_close();
	else
		launchpad_open();
}

/* The Dock's own Launchpad picture, if no icon set has one: a white tile of coloured squares. */
static cairo_surface_t *launchpad_icon(void)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ICON_SRC, ICON_SRC);
	cairo_t *cr = cairo_create(s);
	double m = ICON_SRC * .08, w = ICON_SRC - 2 * m;
	rounded(cr, m, m + 3, w, w, w * .22);
	cairo_set_source_rgba(cr, 0, 0, 0, .25);
	cairo_fill(cr);
	rounded(cr, m, m, w, w, w * .22);
	cairo_set_source_rgb(cr, .96, .96, .97);
	cairo_fill(cr);
	static const double colours[9][3] = {{.30, .78, .40}, {1, .76, .18}, {1, .58, .16}, {.94, .30, .28}, {.62, .64, .68},
					     {.93, .33, .55}, {.62, .42, .86}, {.26, .55, .96}, {.24, .78, .86}};
	double cell = w * .2, gap = (w - 3 * cell) / 4;
	for (int i = 0; i < 9; i++) {
		rounded(cr, m + gap + (i % 3) * (cell + gap), m + gap + (i / 3) * (cell + gap), cell, cell, cell * .25);
		cairo_set_source_rgb(cr, colours[i][0], colours[i][1], colours[i][2]);
		cairo_fill(cr);
	}
	cairo_destroy(cr);
	return s;
}
