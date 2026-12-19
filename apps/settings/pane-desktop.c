/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Desktop & Dock: the wallpaper, the Dock's size and magnification, and the desktop's
 * effects. The same files the menu bar's own windows write, and the menu bar told:
 *
 *   ~/.config/g4linux/wallpaper   the picture's path (g4-shell --wallpaper FILE sets it)
 *   ~/.config/g4linux/dock-size   [Dock] Size=28-96, Magnify=0 (off) or up to 192
 *   ~/.config/g4linux/dock-style  [Dock] Style=classic (the first Dock's look) or modern,
 *                                 Shade=0-100 (the glass, light to dark); g4-shell reads
 *                                 it as it starts, so it's restarted
 *   ~/.config/g4linux/effects     shadows, fade, genie, cube, wobbly: =1 or =0
 *                                 (g4-compositor reads it again on SIGUSR1)
 *   ~/.config/g4linux/no-effects, effects-on   the compositor off, or on at each login
 *   ~/.config/g4linux/menubar     processor=yes: the processor's load and temperature in
 *                                 the menu bar; programs=yes: the Programs menu in it
 *                                 (g4-shell --open menubar)
 *   ~/.config/g4linux/hot-corners top-left= top-right= bottom-left= bottom-right=: what
 *                                 each corner does (g4-shell --open hotcorners; see its
 *                                 hotcorners.h)
 */
#define _GNU_SOURCE
#include "settings.h"

#include <glib/gstdio.h>
#include <signal.h>
#include <string.h>

#define THUMB_W 128
#define THUMB_H 96

static GtkWidget *flow, *size_scale, *mag_switch, *mag_scale, *fx_switch, *fx_checks[5], *style_buttons[2];
static GtkWidget *processor_switch, *programs_switch;
static guint dock_timer, thumb_idle;
static GPtrArray *thumb_queue;          /* flowbox children still to get their pictures */

/* ---- The wallpaper ---- */

/* G4 Linux's default: the first of these there is (as g4-shell and the lock screen find it). */
static char *default_wallpaper(void)
{
	const char *first[] = {"/wallpapers/aoraki-dusk.jpg", "/wallpapers/tokangawha.jpg", "/wallpapers/tasman.jpg", "/wallpapers/AltiVec.jpg"};
	for (guint i = 0; i < G_N_ELEMENTS(first); i++) {
		g_autofree char *rel = g_strconcat(DATA, first[i], NULL);
		char *p = sys_path(rel);
		if (g_file_test(p, G_FILE_TEST_EXISTS))
			return p;
		g_free(p);
	}
	return NULL;
}

/* A wallpaper's old name, kept as a link to the picture beside it (split-apple.jpg, now
 * tokangawha.jpg): the picture itself, which is the one the chooser lists. */
static char *real_wallpaper(char *file)
{
	if (!g_file_test(file, G_FILE_TEST_IS_SYMLINK))
		return file;
	g_autofree char *to = g_file_read_link(file, NULL);
	if (!to || strchr(to, '/'))
		return file;
	g_autofree char *dir = g_path_get_dirname(file);
	g_free(file);
	return g_build_filename(dir, to, NULL);
}

/* The one chosen, or G4 Linux's default. */
static char *current_wallpaper(void)
{
	g_autofree char *f = config_path("wallpaper");
	char *chosen = NULL;
	if (g_file_get_contents(f, &chosen, NULL, NULL)) {
		g_strstrip(chosen);
		if (g_file_test(chosen, G_FILE_TEST_IS_REGULAR))
			return real_wallpaper(chosen);
		g_free(chosen);
	}
	return default_wallpaper();
}

/* "10.5-Leopard.jpg" -> "10.5 Leopard", as the menu bar's window names them. */
static char *picture_name(const char *file)
{
	g_autofree char *base = g_path_get_basename(file);
	char *dot = strrchr(base, '.');
	if (dot)
		*dot = 0;
	gboolean first = TRUE;
	for (char *c = base; *c; c++) {
		if (*c == '-' || *c == '_') {
			*c = ' ';
			first = TRUE;
		} else {
			if (first)
				*c = g_ascii_toupper(*c);
			first = FALSE;
		}
	}
	return g_steal_pointer(&base);
}

static int by_version(gconstpointer a, gconstpointer b) { return strverscmp(*(char **)a, *(char **)b); }

/* ---- G4 Linux's photographs: their order and credits (wallpapers/CREDITS.md) ---- */

typedef struct {
	char *place, *photographer, *licence;
} Credit;

static GHashTable *credits;        /* file name -> Credit */
static GPtrArray *credit_order;    /* the file names, as CREDITS.md lists them */
static char *default_name;         /* the default's file name */
static GtkWidget *credit_label;

static void credit_free(gpointer p)
{
	Credit *c = p;
	g_free(c->place);
	g_free(c->photographer);
	g_free(c->licence);
	g_free(c);
}

/* A table cell as words: Markdown's links kept as their text ("[CC BY 2.0](https://…)" ->
 * "CC BY 2.0"), code marks dropped, kept short. Shown as text, never as markup. */
static char *cell_words(const char *s)
{
	GString *o = g_string_new(NULL);
	for (const char *p = s; *p;) {
		const char *mid = *p == '[' ? strstr(p, "](") : NULL, *end = mid ? strchr(mid + 2, ')') : NULL;
		if (mid && end) {
			g_string_append_len(o, p + 1, mid - p - 1);
			p = end + 1;
		} else {
			if (*p != '`')
				g_string_append_c(o, *p);
			p++;
		}
	}
	char *w = g_strstrip(g_string_free(o, FALSE));
	if (g_utf8_strlen(w, -1) > 120) {
		char *t = g_strdup_printf("%.*s…", (int)(g_utf8_offset_to_pointer(w, 119) - w), w);
		g_free(w);
		w = t;
	}
	return w;
}

/* CREDITS.md's table: | `NAME.jpg` (a note) | Place | Photographer | Licence | Source | Changes | */
static void credits_load(void)
{
	if (credits)
		return;
	credits = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, credit_free);
	credit_order = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *dflt = default_wallpaper();
	default_name = dflt ? g_path_get_basename(dflt) : NULL;
	g_autofree char *path = sys_path(DATA "/wallpapers/CREDITS.md"), *text = NULL;
	if (!g_file_get_contents(path, &text, NULL, NULL) || !g_utf8_validate(text, -1, NULL))
		return;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (int i = 0; lines[i]; i++) {
		if (!g_str_has_prefix(lines[i], "| `"))
			continue;
		g_auto(GStrv) cell = g_strsplit(lines[i], "|", -1);
		if (g_strv_length(cell) < 6)
			continue;
		const char *a = strchr(cell[1], '`'), *b = a ? strchr(a + 1, '`') : NULL;
		g_autofree char *name = a && b && b > a + 1 ? g_strndup(a + 1, b - a - 1) : NULL;
		if (!name || strchr(name, '/') || g_hash_table_contains(credits, name))
			continue;
		Credit *c = g_new0(Credit, 1);
		c->place = cell_words(cell[2]);
		c->photographer = cell_words(cell[3]);
		c->licence = cell_words(cell[4]);
		char *note = strstr(c->licence, " (");   /* "Public domain (dedication on the file page)" */
		if (note)
			*note = 0;
		g_ptr_array_add(credit_order, g_strdup(name));
		g_hash_table_insert(credits, g_steal_pointer(&name), c);
	}
}

/* Where a picture of G4 Linux's comes: the default, the other photographs as CREDITS.md
 * lists them, then AltiVec and Tasman (G4 Linux's own drawings), then any others (the
 * Mac's, on personal builds) by name. */
static int rank_of(const char *path)
{
	g_autofree char *base = g_path_get_basename(path);
	if (default_name && !strcmp(base, default_name))
		return 0;
	for (guint i = 0; i < credit_order->len; i++)
		if (!strcmp(base, credit_order->pdata[i]))
			return 1 + (int)i;
	if (!strcmp(base, "AltiVec.jpg"))
		return 900;
	if (!strcmp(base, "tasman.jpg"))
		return 901;
	return 1000;
}

static int by_place(gconstpointer a, gconstpointer b)
{
	const char *x = *(char **)a, *y = *(char **)b;
	int rx = rank_of(x), ry = rank_of(y);
	return rx != ry ? (rx < ry ? -1 : 1) : strverscmp(x, y);
}

/* G4 Linux's wallpapers (less any the system hides), in their order (by_place), then the
 * person's own in ~/Pictures/Wallpapers by name: what the menu bar's Wallpaper window shows. */
static GPtrArray *all_wallpapers(void)
{
	credits_load();
	GPtrArray *files = g_ptr_array_new_with_free_func(g_free);
	g_autofree char *sys = sys_path(DATA "/wallpapers");
	g_autofree char *own = g_build_filename(g_get_home_dir(), "Pictures", "Wallpapers", NULL);
	g_autofree char *hidden_file = g_build_filename(sys, "hidden.list", NULL), *hide_text = NULL;
	g_auto(GStrv) hidden = g_file_get_contents(hidden_file, &hide_text, NULL, NULL) ? g_strsplit(hide_text, "\n", -1) : NULL;
	const char *dirs[] = {sys, own};
	for (int d = 0; d < 2; d++) {
		g_autoptr(GDir) dir = g_dir_open(dirs[d], 0, NULL);
		guint from = files->len;
		for (const char *n; dir && (n = g_dir_read_name(dir));) {
			if (!(g_str_has_suffix(n, ".jpg") || g_str_has_suffix(n, ".jpeg") || g_str_has_suffix(n, ".png")) ||
			    (d == 0 && hidden && g_strv_contains((const char *const *)hidden, n)))
				continue;
			char *path = g_build_filename(dirs[d], n, NULL);
			/* (a system picture's old name, a link to it: listed once, by its own name) */
			if (d == 0 && g_file_test(path, G_FILE_TEST_IS_SYMLINK))
				g_free(path);
			else
				g_ptr_array_add(files, path);
		}
		if (files->len > from)
			qsort(files->pdata + from, files->len - from, sizeof(gpointer), d == 0 ? by_place : by_version);
	}
	return files;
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

/* A small picture with rounded corners: the one made when the system was built
 * (wallpapers/thumbs/NAME), else made now (a JPEG is read at the small size). */
static cairo_surface_t *thumbnail(const char *file)
{
	g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
	g_autofree char *small = g_build_filename(dir, "thumbs", base, NULL);
	g_autoptr(GdkPixbuf) p = gdk_pixbuf_new_from_file_at_scale(small, THUMB_W, -1, TRUE, NULL);
	if (!p)
		p = gdk_pixbuf_new_from_file_at_scale(file, THUMB_W * 2, THUMB_H * 2, TRUE, NULL);
	cairo_surface_t *c = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, THUMB_W, THUMB_H);
	cairo_t *cr = cairo_create(c);
	rounded(cr, 0, 0, THUMB_W, THUMB_H, 6);
	cairo_clip(cr);
	cairo_set_source_rgb(cr, .82, .82, .85);
	cairo_paint(cr);
	if (p) {
		/* Filled, cut to the tile's shape. */
		double k = MAX((double)THUMB_W / gdk_pixbuf_get_width(p), (double)THUMB_H / gdk_pixbuf_get_height(p));
		cairo_translate(cr, (THUMB_W - gdk_pixbuf_get_width(p) * k) / 2, (THUMB_H - gdk_pixbuf_get_height(p) * k) / 2);
		cairo_scale(cr, k, k);
		gdk_cairo_set_source_pixbuf(cr, p, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
		cairo_paint(cr);
	}
	cairo_destroy(cr);
	return c;
}

/* Pictures one at a time, between other things: the pane shows at once, even on a G4. */
static gboolean next_thumb(gpointer u)
{
	(void)u;
	if (!thumb_queue || !thumb_queue->len) {
		thumb_idle = 0;
		return G_SOURCE_REMOVE;
	}
	GtkWidget *child = g_ptr_array_steal_index(thumb_queue, 0);
	GtkWidget *image = g_object_get_data(G_OBJECT(child), "image");
	cairo_surface_t *s = thumbnail(g_object_get_data(G_OBJECT(child), "file"));
	gtk_image_set_from_surface(GTK_IMAGE(image), s);
	cairo_surface_destroy(s);
	g_object_unref(child);
	return G_SOURCE_CONTINUE;
}

static GtkWidget *add_tile(const char *file)
{
	g_autofree char *name = picture_name(file);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3), *label = gtk_label_new(name);
	gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(label), 16);
	GtkWidget *image = gtk_image_new();
	gtk_widget_set_size_request(image, THUMB_W, THUMB_H);
	gtk_box_pack_start(GTK_BOX(box), image, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
	GtkWidget *child = gtk_flow_box_child_new();
	gtk_widget_set_tooltip_text(child, name);
	gtk_container_add(GTK_CONTAINER(child), box);
	g_object_set_data_full(G_OBJECT(child), "file", g_strdup(file), g_free);
	g_object_set_data(G_OBJECT(child), "image", image);
	gtk_container_add(GTK_CONTAINER(flow), child);
	gtk_widget_show_all(child);
	g_ptr_array_add(thumb_queue, g_object_ref(child));
	if (!thumb_idle)
		thumb_idle = g_idle_add(next_thumb, NULL);
	return child;
}

static void select_current(void)
{
	g_autofree char *now = current_wallpaper();
	GList *kids = gtk_container_get_children(GTK_CONTAINER(flow));
	gtk_flow_box_unselect_all(GTK_FLOW_BOX(flow));
	for (GList *k = kids; k; k = k->next)
		if (!g_strcmp0(g_object_get_data(G_OBJECT(k->data), "file"), now))
			gtk_flow_box_select_child(GTK_FLOW_BOX(flow), k->data);
	g_list_free(kids);
}

/* Under the pictures: the selected photograph's place, photographer and licence (CREDITS.md). */
static void update_credit(void)
{
	if (!credit_label)
		return;
	GList *sel = gtk_flow_box_get_selected_children(GTK_FLOW_BOX(flow));
	const char *file = sel ? g_object_get_data(G_OBJECT(sel->data), "file") : NULL;
	g_list_free(sel);
	Credit *c = NULL;
	if (file && credits) {
		g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
		g_autofree char *sys = sys_path(DATA "/wallpapers");
		if (!g_strcmp0(dir, sys))
			c = g_hash_table_lookup(credits, base);
	}
	g_autofree char *text = c ? g_strdup_printf("%s. Photo: %s, %s.", c->place, c->photographer, c->licence) : NULL;
	gtk_label_set_text(GTK_LABEL(credit_label), text ? text : "");
	gtk_widget_set_visible(credit_label, text != NULL);
}

static void on_selection(GtkFlowBox *f, gpointer u)
{
	(void)f; (void)u;
	update_credit();
}

static void set_wallpaper(const char *file)
{
	/* What g4-shell --wallpaper does: the running menu bar changes it, and notes it in
	 * ~/.config/g4linux/wallpaper. Noted here too, for when no menu bar is running. */
	shell_wallpaper(file);
	g_autofree char *f = config_path("wallpaper"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_file_set_contents(f, file, -1, NULL);
}

static void on_pick(GtkFlowBox *f, GtkFlowBoxChild *c, gpointer u)
{
	(void)f; (void)u;
	const char *file = g_object_get_data(G_OBJECT(c), "file");
	g_autofree char *now = current_wallpaper();
	if (file && g_strcmp0(file, now))
		set_wallpaper(file);
}

static void on_choose(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	GtkWidget *d = gtk_file_chooser_dialog_new("Choose a Picture", GTK_WINDOW(settings_window), GTK_FILE_CHOOSER_ACTION_OPEN,
						   "Cancel", GTK_RESPONSE_CANCEL, "Choose", GTK_RESPONSE_ACCEPT, NULL);
	gtk_window_set_default_size(GTK_WINDOW(d), 700, 470);     /* within the 12-inch's screen */
	GtkFileFilter *pics = gtk_file_filter_new();
	gtk_file_filter_set_name(pics, "Pictures");
	gtk_file_filter_add_mime_type(pics, "image/jpeg");
	gtk_file_filter_add_mime_type(pics, "image/png");
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), pics);
	g_autofree char *pictures = g_build_filename(g_get_home_dir(), "Pictures", NULL);
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), g_file_test(pictures, G_FILE_TEST_IS_DIR) ? pictures : g_get_home_dir());
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *file = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
		int w = 0, h = 0;
		if (!file || !gdk_pixbuf_get_file_info(file, &w, &h) || w < 1 || h < 1) {
			message("That file isn't a picture System Settings can show.", "Choose a JPEG or PNG picture.");
		} else {
			set_wallpaper(file);
			GList *kids = gtk_container_get_children(GTK_CONTAINER(flow));
			gboolean there = FALSE;
			for (GList *k = kids; k; k = k->next)
				there |= !g_strcmp0(g_object_get_data(G_OBJECT(k->data), "file"), file);
			g_list_free(kids);
			if (!there)
				add_tile(file);
			select_current();
		}
	}
	gtk_widget_destroy(d);
}

/* ---- The Dock ---- */

static void dock_load(int *size, int *mag)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = config_path("dock-size");
	*size = 37;
	*mag = 75;   /* g4-shell's first Dock: small, magnifying to 75 */
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return;
	int s = g_key_file_get_integer(k, "Dock", "Size", NULL), m = g_key_file_get_integer(k, "Dock", "Magnify", NULL);
	if (s >= 28 && s <= 96)
		*size = s;
	*mag = m > *size ? MIN(m, 192) : 0;
}

static gboolean dock_save(gpointer u)
{
	(void)u;
	dock_timer = 0;
	int size = (int)gtk_range_get_value(GTK_RANGE(size_scale));
	int mag = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(mag_switch)) ? MIN(MAX((int)gtk_range_get_value(GTK_RANGE(mag_scale)), size + 8), 192) : 0;
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_set_integer(k, "Dock", "Size", size);
	g_key_file_set_integer(k, "Dock", "Magnify", mag);
	g_autofree char *f = config_path("dock-size"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_key_file_save_to_file(k, f, NULL);
	shell_open("dock");      /* the menu bar reads it again */
	return G_SOURCE_REMOVE;
}

static void on_dock_changed(void)
{
	gtk_widget_set_sensitive(mag_scale, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(mag_switch)));
	/* Once the slider rests: redrawing the Dock costs a G4 something. */
	if (dock_timer)
		g_source_remove(dock_timer);
	dock_timer = g_timeout_add(250, dock_save, NULL);
}
static void on_dock_scale(GtkRange *r, gpointer u) { (void)r; (void)u; on_dock_changed(); }
static void on_mag_switch(GObject *o, GParamSpec *ps, gpointer u) { (void)o; (void)ps; (void)u; on_dock_changed(); }

/* The Dock's style and glass, ~/.config/g4linux/dock-style: Style=modern (the default:
 * the Mac's rounded, lighter Dock, a dot under each open program) or classic (nearly
 * square corners, darker glass, a triangle under each); Shade=0 (light white frost) to 100 (dark smoke),
 * and without it, the style's own (80 classic, 20 modern). Each is kept when the
 * other changes. g4-shell reads the file only as it starts (load_dock_style). */
static const char *styles[2] = {"classic", "modern"};
static GtkWidget *shade_scale;
static gboolean shade_held;             /* the slider's being dragged */
static guint shade_timer;

static GKeyFile *style_file(void)
{
	GKeyFile *k = g_key_file_new();
	g_autofree char *f = config_path("dock-style");
	g_key_file_load_from_file(k, f, G_KEY_FILE_KEEP_COMMENTS, NULL);
	return k;
}

static int dock_style(void)
{
	g_autoptr(GKeyFile) k = style_file();
	g_autofree char *style = g_key_file_get_string(k, "Dock", "Style", NULL);
	return !style || g_strcmp0(style, "classic");   /* as g4-shell reads it: modern unless it says classic */
}

/* The shade the Dock has: the file's, else its style's. */
static int dock_shade(void)
{
	g_autoptr(GKeyFile) k = style_file();
	g_autoptr(GError) e = NULL;
	int shade = g_key_file_get_integer(k, "Dock", "Shade", &e);
	return e ? (dock_style() ? 20 : 80) : CLAMP(shade, 0, 100);
}

/* Save, then end this account's g4-shell: the session starts it again at once, and it
 * reads the new look as it starts (what `pkill -x g4-shell` does, for this account's alone). */
static void style_save(GKeyFile *k)
{
	g_autofree char *f = config_path("dock-style"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	if (!g_key_file_save_to_file(k, f, NULL)) {
		message("The Dock's look couldn't be saved.", "~/.config/g4linux/dock-style couldn't be written.");
		return;
	}
	signal_mine("g4-shell", SIGTERM);
}

static void on_shade(GtkRange *r, gpointer u);

static void show_shade(int v)
{
	block_signals(shade_scale, on_shade, TRUE);
	gtk_range_set_value(GTK_RANGE(shade_scale), v);
	block_signals(shade_scale, on_shade, FALSE);
}

static void on_style(GtkToggleButton *b, gpointer data)
{
	int want = GPOINTER_TO_INT(data);
	if (!gtk_toggle_button_get_active(b) || want == dock_style())
		return;
	g_autoptr(GKeyFile) k = style_file();
	g_key_file_set_string(k, "Dock", "Style", styles[want]);
	style_save(k);
	show_shade(dock_shade());       /* (the new style's own, unless a shade was chosen) */
}

static void shade_commit(void)
{
	if (shade_timer)
		g_source_remove(shade_timer);
	shade_timer = 0;
	int v = (int)gtk_range_get_value(GTK_RANGE(shade_scale));
	g_autoptr(GKeyFile) k = style_file();
	g_autoptr(GError) e = NULL;
	int now = g_key_file_get_integer(k, "Dock", "Shade", &e);
	if (!e && now == v)
		return;
	g_key_file_set_integer(k, "Dock", "Shade", v);
	style_save(k);
}

static gboolean shade_rested(gpointer u) { (void)u; shade_timer = 0; shade_commit(); return G_SOURCE_REMOVE; }

/* Restarting the Dock costs a G4 a moment: once the slider's let go (or, moved with
 * the keys, once they rest), not at each step. */
static void on_shade(GtkRange *r, gpointer u)
{
	(void)r; (void)u;
	if (shade_held)
		return;
	if (shade_timer)
		g_source_remove(shade_timer);
	shade_timer = g_timeout_add(700, shade_rested, NULL);
}

static gboolean on_shade_press(GtkWidget *w, GdkEvent *e, gpointer u) { (void)w; (void)e; (void)u; shade_held = TRUE; return FALSE; }
static gboolean on_shade_release(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	shade_held = FALSE;
	shade_commit();
	return FALSE;
}

/* ---- Effects ---- */

static const char *fx_keys[5] = {"shadows", "fade", "genie", "cube", "wobbly"};
static const char *fx_names[5] = {"Window shadows", "Fade windows in and out", "Genie into the Dock",
				  "Cube between workspaces", "Wobbly windows"};
static const int fx_default[5] = {0, 1, 1, 1, 0};   /* as g4-compositor: shadows off unless chosen */

static int effect_on(const char *key, int fallback)
{
	g_autofree char *f = config_path("effects");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	return kv_get(kv, key) ? kv_get_int(kv, key, fallback) != 0 : fallback;
}

static void on_effect(GtkToggleButton *b, gpointer key)
{
	/* The whole file, as the menu bar writes it, then the compositor told. */
	GString *out = g_string_new("");
	for (int i = 0; i < 5; i++)
		g_string_append_printf(out, "%s=%d\n", fx_keys[i],
				       !strcmp(fx_keys[i], key) ? gtk_toggle_button_get_active(b) : effect_on(fx_keys[i], fx_default[i]));
	g_autofree char *f = config_path("effects"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_file_set_contents(f, out->str, -1, NULL);
	g_string_free(out, TRUE);
	signal_mine("g4-compositor", SIGUSR1);
}

static void fx_sensitive(gboolean on)
{
	for (int i = 0; i < 5; i++)
		if (fx_checks[i])
			gtk_widget_set_sensitive(fx_checks[i], on);
}

static void on_fx_switch(GObject *o, GParamSpec *ps, gpointer u)
{
	(void)ps; (void)u;
	gboolean on = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(o));
	/* Kept both ways, as the menu bar keeps it: no-effects when off; effects-on when on,
	 * which starts it at login where G4 Linux hasn't proven the chip (g4-session). */
	g_autofree char *off = config_path("no-effects"), *yes = config_path("effects-on"), *dir = g_path_get_dirname(off);
	g_mkdir_with_parents(dir, 0755);
	if (on) {
		g_unlink(off);
		g_file_set_contents(yes, "", 0, NULL);
		g_autoptr(GPtrArray) running = my_processes("g4-compositor");
		if (!running->len) {
			const char *argv[] = {"g4-compositor", NULL};
			spawn(argv);
		}
	} else {
		g_unlink(yes);
		g_file_set_contents(off, "", 0, NULL);
		signal_mine("g4-compositor", SIGTERM);
	}
	fx_sensitive(on);
}

static void on_composited(GdkScreen *s, gpointer u)
{
	(void)u;
	if (!fx_switch)
		return;
	block_signals(fx_switch, on_fx_switch, TRUE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fx_switch), gdk_screen_is_composited(s));
	block_signals(fx_switch, on_fx_switch, FALSE);
	fx_sensitive(gdk_screen_is_composited(s));
}

/* ---- The menu bar ---- */

static gboolean menubar_opt(const char *key)
{
	g_autofree char *f = config_path("menubar");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	return kv_get_bool(kv, key, FALSE);
}

static void on_processor(GObject *o, GParamSpec *ps, gpointer key)
{
	(void)ps;
	g_autofree char *f = config_path("menubar");
	g_autoptr(KvFile) kv = kv_load(f, "# The menu bar's items, from System Settings.\n");
	kv_set_bool(kv, key, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(o)));
	kv_save(kv);
	shell_open("menubar");
}

/* ---- Hot Corners, as the Mac's: a choice at each corner of a little screen ---- */

static const char *const hc_corners[4] = {"top-left", "top-right", "bottom-left", "bottom-right"};
static const char *const hc_ids[] = {"none", "mission-control", "application-windows", "desktop", "launchpad",
				     "notification-center", "lock-screen"};
static const char *const hc_labels[] = {"–", "All Windows", "Application Windows", "Desktop", "Launchpad",
					"Notification Center", "Lock Screen"};

static void on_corner(GtkComboBox *c, gpointer corner)
{
	const char *id = gtk_combo_box_get_active_id(c);
	if (!id)
		return;
	g_autofree char *f = config_path("hot-corners");
	g_autoptr(KvFile) kv = kv_load(f, "# Hot Corners, from System Settings > Desktop & Dock.\n");
	kv_set(kv, corner, id);
	kv_save(kv);
	shell_open("hotcorners");
}

static gboolean draw_little_screen(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, H);
	cairo_pattern_add_color_stop_rgb(p, 0, .35, .62, .92);
	cairo_pattern_add_color_stop_rgb(p, 1, .07, .22, .55);
	cairo_rectangle(cr, 4, 4, W - 8, H - 8);
	cairo_set_source(cr, p);
	cairo_fill(cr);
	cairo_pattern_destroy(p);
	cairo_set_source_rgba(cr, 1, 1, 1, .8);
	cairo_rectangle(cr, 4, 4, W - 8, 6);              /* the menu bar */
	cairo_fill(cr);
	cairo_rectangle(cr, W * .3, H - 14, W * .4, 7);   /* the Dock */
	cairo_fill(cr);
	cairo_set_source_rgb(cr, .2, .2, .22);
	cairo_set_line_width(cr, 3);
	cairo_rectangle(cr, 2.5, 2.5, W - 5, H - 5);
	cairo_stroke(cr);
	return TRUE;
}

static void on_hot_corners(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	GtkWidget *d = gtk_dialog_new_with_buttons("Hot Corners", GTK_WINDOW(settings_window),
						   GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "OK", GTK_RESPONSE_OK, NULL);
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
	gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
	GtkWidget *screen = gtk_drawing_area_new();
	gtk_widget_set_size_request(screen, 180, 112);
	g_signal_connect(screen, "draw", G_CALLBACK(draw_little_screen), NULL);
	gtk_grid_attach(GTK_GRID(grid), screen, 1, 1, 1, 1);
	g_autofree char *f = config_path("hot-corners");
	g_autoptr(KvFile) kv = kv_load(f, NULL);
	/* All Windows and Application Windows are the compositor's (it draws them): offered
	 * always, greyed while it isn't drawing the screen, with what they need said below.
	 * Desktop works either way (without it, g4-wm hides the windows: hotcorners.h). */
	gboolean fx = gdk_screen_is_composited(gtk_widget_get_screen(d));
	for (int i = 0; i < 4; i++) {
		GtkListStore *store = gtk_list_store_new(3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN);
		for (guint k = 0; k < G_N_ELEMENTS(hc_ids); k++)
			gtk_list_store_insert_with_values(store, NULL, -1, 0, hc_ids[k], 1, hc_labels[k],
							  2, fx || (k != 1 && k != 2), -1);
		GtkWidget *c = gtk_combo_box_new_with_model(GTK_TREE_MODEL(store));
		g_object_unref(store);
		gtk_combo_box_set_id_column(GTK_COMBO_BOX(c), 0);
		GtkCellRenderer *r = gtk_cell_renderer_text_new();
		gtk_cell_layout_pack_start(GTK_CELL_LAYOUT(c), r, TRUE);
		gtk_cell_layout_set_attributes(GTK_CELL_LAYOUT(c), r, "text", 1, "sensitive", 2, NULL);
		const char *now = kv_get(kv, hc_corners[i]);
		if (!now || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(c), now))
			gtk_combo_box_set_active(GTK_COMBO_BOX(c), 0);
		g_signal_connect(c, "changed", G_CALLBACK(on_corner), (gpointer)hc_corners[i]);
		gtk_widget_set_valign(c, i < 2 ? GTK_ALIGN_START : GTK_ALIGN_END);
		gtk_grid_attach(GTK_GRID(grid), c, i & 1 ? 2 : 0, i & 2 ? 2 : 0, 1, 1);
	}
	if (!fx) {
		GtkWidget *hint = note_new("All Windows and Application Windows need Desktop Effects, in Settings \xe2\x80\xba Desktop & Dock.");
		gtk_widget_set_halign(hint, GTK_ALIGN_CENTER);
		gtk_grid_attach(GTK_GRID(grid), hint, 0, 3, 3, 1);
	}
	gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(d))), grid, TRUE, TRUE, 0);
	gtk_widget_show_all(d);
	gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
}

/* ---- The pane ---- */

void desktop_shown(void)
{
	select_current();
	int style = dock_style();
	for (int i = 0; i < 2; i++)
		block_signals(style_buttons[i], on_style, TRUE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(style_buttons[style]), TRUE);
	for (int i = 0; i < 2; i++)
		block_signals(style_buttons[i], on_style, FALSE);
	show_shade(dock_shade());
	int size, mag;
	dock_load(&size, &mag);
	block_signals(size_scale, on_dock_scale, TRUE);
	block_signals(mag_scale, on_dock_scale, TRUE);
	block_signals(mag_switch, on_mag_switch, TRUE);
	gtk_range_set_value(GTK_RANGE(size_scale), size);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(mag_switch), mag > 0);
	if (mag)
		gtk_range_set_value(GTK_RANGE(mag_scale), mag);
	gtk_widget_set_sensitive(mag_scale, mag > 0);
	block_signals(size_scale, on_dock_scale, FALSE);
	block_signals(mag_scale, on_dock_scale, FALSE);
	block_signals(mag_switch, on_mag_switch, FALSE);
	for (int i = 0; i < 5; i++)
		if (fx_checks[i]) {
			block_signals(fx_checks[i], on_effect, TRUE);
			gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fx_checks[i]), effect_on(fx_keys[i], fx_default[i]));
			block_signals(fx_checks[i], on_effect, FALSE);
		}
	block_signals(processor_switch, on_processor, TRUE);
	block_signals(programs_switch, on_processor, TRUE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(processor_switch), menubar_opt("processor"));
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(programs_switch), menubar_opt("programs"));
	block_signals(processor_switch, on_processor, FALSE);
	block_signals(programs_switch, on_processor, FALSE);
	on_composited(gdk_screen_get_default(), NULL);
}

GtkWidget *desktop_build(void)
{
	GtkWidget *page = page_new();
	thumb_queue = g_ptr_array_new();

	/* Wallpaper */
	GtkWidget *g = group_new(page, "Wallpaper");
	flow = gtk_flow_box_new();
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(flow), TRUE);
	gtk_flow_box_set_activate_on_single_click(GTK_FLOW_BOX(flow), TRUE);
	gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(flow), 3);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow), 6);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow), 4);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow), 4);
	g_signal_connect(flow, "child-activated", G_CALLBACK(on_pick), NULL);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), THUMB_H + 34);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 2 * (THUMB_H + 34));
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	gtk_container_add(GTK_CONTAINER(scroll), flow);
	group_add(g, scroll);
	credit_label = note_new("");
	gtk_widget_set_no_show_all(credit_label, TRUE);
	group_add(g, credit_label);
	g_signal_connect(flow, "selected-children-changed", G_CALLBACK(on_selection), NULL);
	g_autoptr(GPtrArray) files = all_wallpapers();
	for (guint i = 0; i < files->len; i++)
		add_tile(files->pdata[i]);
	g_autofree char *now = current_wallpaper();
	if (now && !g_ptr_array_find_with_equal_func(files, now, g_str_equal, NULL))
		add_tile(now);
	GtkWidget *choose = gtk_button_new_with_label("Choose a Picture…");
	g_signal_connect(choose, "clicked", G_CALLBACK(on_choose), NULL);
	GtkWidget *row = group_row(g, NULL, choose);
	gtk_box_pack_start(GTK_BOX(row), note_new("Your own pictures in Pictures › Wallpapers show here too."), TRUE, TRUE, 0);

	/* Dock */
	g = group_new(page, "Dock");
	/* Two buttons side by side, as the Mac's segmented controls: Classic first. */
	GtkWidget *seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(seg), "linked");
	gtk_style_context_add_class(gtk_widget_get_style_context(seg), "g4s-seg");
	for (int i = 0; i < 2; i++) {
		style_buttons[i] = i ? gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(style_buttons[0]), "Modern")
				     : gtk_radio_button_new_with_label(NULL, "Classic");
		gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(style_buttons[i]), FALSE);
		gtk_widget_set_size_request(style_buttons[i], 90, -1);
		g_signal_connect(style_buttons[i], "toggled", G_CALLBACK(on_style), GINT_TO_POINTER(i));
		gtk_box_pack_start(GTK_BOX(seg), style_buttons[i], FALSE, FALSE, 0);
	}
	group_row(g, "Style", seg);
	group_row(g, "Glass", slider_new(0, 100, 1, "Light", "Dark", &shade_scale));
	g_signal_connect(shade_scale, "value-changed", G_CALLBACK(on_shade), NULL);
	g_signal_connect(shade_scale, "button-press-event", G_CALLBACK(on_shade_press), NULL);
	g_signal_connect(shade_scale, "button-release-event", G_CALLBACK(on_shade_release), NULL);
	group_row(g, "Size", slider_new(28, 96, 1, "Small", "Large", &size_scale));
	mag_switch = switch_new(FALSE, NULL, NULL);
	group_row(g, "Magnification", mag_switch);
	group_row(g, NULL, slider_new(40, 192, 1, "Min", "Max", &mag_scale));
	gtk_range_set_value(GTK_RANGE(mag_scale), 128);
	g_signal_connect(size_scale, "value-changed", G_CALLBACK(on_dock_scale), NULL);
	g_signal_connect(mag_scale, "value-changed", G_CALLBACK(on_dock_scale), NULL);
	g_signal_connect(mag_switch, "notify::active", G_CALLBACK(on_mag_switch), NULL);

	/* Menu bar */
	g = group_new(page, "Menu Bar");
	processor_switch = switch_new(FALSE, G_CALLBACK(on_processor), "processor");
	group_row(g, "Show the processor and temperature", processor_switch);
	programs_switch = switch_new(FALSE, G_CALLBACK(on_processor), "programs");
	group_row(g, "Show the Programs menu", programs_switch);
	row_note(page, "Its window has Activity Monitor and System Information. Activity Monitor is always in Utilities.");

	/* Hot Corners */
	g = group_new(page, "Hot Corners");
	GtkWidget *corners = gtk_button_new_with_label("Hot Corners…");
	g_signal_connect(corners, "clicked", G_CALLBACK(on_hot_corners), NULL);
	GtkWidget *hr = group_row(g, NULL, corners);
	gtk_box_pack_start(GTK_BOX(hr), note_new("Something happens when the pointer reaches a corner of the screen."), TRUE, TRUE, 0);

	/* Desktop effects: where G4 Linux's compositor is installed. */
	g_autofree char *compositor = g_find_program_in_path("g4-compositor");
	if (compositor) {
		g = group_new(page, "Desktop Effects");
		fx_switch = switch_new(FALSE, NULL, NULL);
		GtkWidget *r = group_row(g, "Smooth effects", fx_switch);
		(void)r;
		for (int i = 0; i < 5; i++) {
			fx_checks[i] = gtk_check_button_new_with_label(fx_names[i]);
			g_signal_connect(fx_checks[i], "toggled", G_CALLBACK(on_effect), (gpointer)fx_keys[i]);
			group_add(g, fx_checks[i]);
		}
		g_signal_connect(fx_switch, "notify::active", G_CALLBACK(on_fx_switch), NULL);
		g_signal_connect(gdk_screen_get_default(), "composited-changed", G_CALLBACK(on_composited), NULL);
		row_note(page, "The desktop drawn by the graphics chip: windows fade, shrink into the Dock and turn on a cube. "
			       "On a chip G4 Linux hasn't proven, it starts at each login only once turned on here.");
	}
	desktop_shown();
	return page;
}
