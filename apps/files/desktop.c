/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The desktop, drawn by the session's Files (g4-files --daemon), as Finder draws the
 * Mac's: ~/Desktop's files and folders and the disks that are plugged in, as big icons
 * from the top right, down and then to the left, their names in white under them.
 *
 * One window of the desktop kind (_NET_WM_WINDOW_TYPE_DESKTOP), as big as the screen and
 * below everything (g4-wm keeps it there; the compositor gives it no shadow). It draws
 * the wallpaper g4-shell put on the root window (_XROOTPMAP_ID: a picture kept inside
 * the X server, so none of it is held here), and the icons over it; its own background
 * is the root's (ParentRelative), so with no compositor nothing flashes as it draws.
 *
 * Behind it, a Win of its own with no views (Win.desk), so the context menus, Quick View,
 * Get Info, Compress, Share, the tags and the rest are Files' own: window.c hands the
 * few steps that depend on a view (what's chosen, renaming, the keys) to this file.
 *
 * Where each icon is, is remembered (~/.config/g4linux/desktop-places: how far from the
 * top right of the space between the menu bar and the Dock); Clean Up, Sort By and Use
 * Stacks are in the empty desktop's menu, as in Catalina's View menu.
 *
 * ~/.config/g4linux/files.conf, as Finder > Preferences > General:
 *   [Desktop]
 *   Show=true            draw the desktop at all
 *   HardDisks=false      the startup disk and other internal disks
 *   ExternalDisks=true   USB sticks, cards, external disks, cameras
 *   Discs=true           CDs and DVDs
 *   Servers=true         network shares
 *   Stacks=false         Use Stacks (grouped by kind)
 *   SortBy=none          none, grid, name, kind, date, size or tags
 *
 * Nothing runs while nothing happens: no timers, only the folder's watch and the volume
 * monitor (choosing an icon by typing its name goes by the key events' own times).
 * Pictures' previews are made only for the icons showing, and kept with them.
 */
#include "files.h"
#include <gdk/gdkx.h>
#include <cairo-xlib.h>
#include <X11/Xatom.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The look (View Options, [Desktop] in files.conf): the icons' size, the grid's spacing,
 * the names' size and whether they're under the icons or at their right. */
static int icon_px = 64, spacing_px = 0, text_px = 12;
static gboolean label_right, previews = TRUE;
#define ICON icon_px
#define CELL_W (label_right ? icon_px + 150 + spacing_px : MAX(icon_px + 40, 104) + spacing_px)   /* each icon's place */
#define CELL_H (label_right ? MAX(icon_px, 2 * (text_px + 4)) + 16 + spacing_px / 2 : icon_px + 2 * (text_px + 4) + 12 + spacing_px)
#define LABEL_W (label_right ? 144 : CELL_W - 8 - spacing_px)   /* a name's width before it wraps */
#define TOP_PAD 6        /* above an icon in its place */
#define LABEL_GAP 5      /* between an icon and its name */
#define EDGE_R 8         /* between the screen's right edge and the first column */
#define EDGE_T 6         /* under the menu bar */
#define CMD_MASK (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)

enum { DS_NONE, DS_GRID, DS_NAME, DS_KIND, DS_DATE, DS_SIZE, DS_TAGS, N_DS };
static const char *const sort_keys[N_DS] = {"none", "grid", "name", "kind", "date", "size", "tags"};


typedef enum { I_FILE, I_VOLUME, I_STACK } ItemKind;

typedef struct Item {
	ItemKind kind;
	Entry *e;              /* a file's (the Loader's, not owned), a disk's (its own) */
	GMount *mount;         /* a disk's */
	int group;             /* a stack's kind (stack_name) */
	GPtrArray *members;    /* a stack's files (Item*), newest first */
	char *key;             /* its place's name: the file's own, "volume:NAME", "stack:NAME" */
	double x, y;           /* its place's top left, in the window */
} Item;

struct Desktop {
	Win *w;                     /* a Win with no views: Files' menus and windows act on it */
	GtkWidget *win, *fixed, *area, *rename, *anchor;
	GFile *dir;                 /* ~/Desktop */
	GtkTreeStore *store;
	Loader *loader;
	gulong store_sig[2];
	GPtrArray *files;           /* Item* for each file */
	GPtrArray *stack_items;     /* Item* for Use Stacks */
	GPtrArray *vols;            /* Item* for the disks shown */
	GPtrArray *order;           /* what shows, in the grid's order (not owned) */
	GHashTable *by_entry;       /* Entry* -> Item*, to redraw one when its preview comes */
	GHashTable *places;         /* key -> packed place (place_pack) */
	GHashTable *pending;        /* a file's name -> packed place: where it was dropped or made */
	GHashTable *open_stacks;    /* the keys of stacks open now */
	GHashTable *chosen_stacks;  /* the keys of stacks chosen */
	GdkRectangle work;          /* the space between the menu bar and the Dock */
	int sw, sh;                 /* the screen */
	cairo_surface_t *wall;      /* the root window's wallpaper (an X pixmap) */
	Atom a_rootpmap, a_workarea;
	GVolumeMonitor *vm;
	gulong vm_sig[5];
	/* Settings */
	gboolean show_hard, show_ext, show_disc, show_net, use_stacks;
	int sort;
	PangoLayout *layout;        /* for every name: set to each in turn */
	/* The pointer */
	Item *press;                /* the icon pressed on */
	double px, py;              /* where */
	gboolean pressing, banding, toggling, was_chosen;
	double bx0, by0, bx1, by1;  /* the selection rectangle */
	GHashTable *band_before;    /* chosen before the rectangle began (Item*), with Command */
	Item *drop_hl;              /* a folder a drag is over */
	gboolean drop_pending;
	double drop_x, drop_y;
	gboolean menu_point;        /* the empty desktop's menu: new things go where it was */
	double menu_x, menu_y;
	/* The keyboard */
	char *cursor;               /* the key of the icon the arrows go from */
	char typed[64];
	guint32 typed_time;
	char *rename_key;           /* the icon being renamed */
	gboolean name_new;          /* a New Folder asked for here: name it when it comes */
	gboolean focused;
};

static Desktop *desk;

/* ---- Settings ---- */

static char *conf_path(const char *name)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", name, NULL);
}

static gboolean key_bool(GKeyFile *k, const char *key, gboolean def)
{
	GError *e = NULL;
	gboolean v = g_key_file_get_boolean(k, "Desktop", key, &e);
	if (e) {
		g_error_free(e);
		return def;
	}
	return v;
}

/* Whether to draw the desktop at all; and, given one, its settings. */
static gboolean read_settings(Desktop *d)
{
	char *path = conf_path("files.conf");
	GKeyFile *k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL);
	gboolean show = key_bool(k, "Show", TRUE);
	if (d) {
		d->show_hard = key_bool(k, "HardDisks", FALSE);
		d->show_ext = key_bool(k, "ExternalDisks", TRUE);
		d->show_disc = key_bool(k, "Discs", TRUE);
		d->show_net = key_bool(k, "Servers", TRUE);
		d->use_stacks = key_bool(k, "Stacks", FALSE);
		GError *e = NULL;
		int v = g_key_file_get_integer(k, "Desktop", "IconSize", &e);
		icon_px = e ? 64 : CLAMP(v, 16, 128);
		g_clear_error(&e);
		v = g_key_file_get_integer(k, "Desktop", "GridSpacing", &e);
		spacing_px = e ? 0 : CLAMP(v, 0, 60);
		g_clear_error(&e);
		v = g_key_file_get_integer(k, "Desktop", "TextSize", &e);
		text_px = e ? 12 : CLAMP(v, 10, 16);
		g_clear_error(&e);
		char *lp = g_key_file_get_string(k, "Desktop", "LabelPosition", NULL);
		label_right = !g_strcmp0(lp, "right");
		g_free(lp);
		previews = key_bool(k, "IconPreview", TRUE);
		char *s = g_key_file_get_string(k, "Desktop", "SortBy", NULL);
		d->sort = DS_NONE;
		for (int i = 0; s && i < N_DS; i++)
			if (!g_ascii_strcasecmp(s, sort_keys[i]))
				d->sort = i;
		g_free(s);
	}
	g_key_file_free(k);
	g_free(path);
	return show;
}

static void save_settings(Desktop *d)
{
	char *path = conf_path("files.conf"), *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	GKeyFile *k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_KEEP_COMMENTS, NULL);   /* the other settings stay */
	g_key_file_set_boolean(k, "Desktop", "Stacks", d->use_stacks);
	g_key_file_set_string(k, "Desktop", "SortBy", sort_keys[d->sort]);
	g_key_file_set_integer(k, "Desktop", "IconSize", icon_px);
	g_key_file_set_integer(k, "Desktop", "GridSpacing", spacing_px);
	g_key_file_set_integer(k, "Desktop", "TextSize", text_px);
	g_key_file_set_string(k, "Desktop", "LabelPosition", label_right ? "right" : "bottom");
	g_key_file_set_boolean(k, "Desktop", "IconPreview", previews);
	g_key_file_save_to_file(k, path, NULL);
	g_key_file_free(k);
	g_free(dir);
	g_free(path);
}

/* ---- Where the icons are: measured from the top right of the work area, so a wider
 * screen keeps them at the right ---- */

static gpointer place_pack(int dx, int dy)
{
	return GUINT_TO_POINTER(((guint)CLAMP(dx, 0, 32767) << 16) | (guint)CLAMP(dy, 0, 32767));
}

static void place_unpack(gpointer p, int *dx, int *dy)
{
	guint v = GPOINTER_TO_UINT(p);
	*dx = (int)(v >> 16);
	*dy = (int)(v & 0xffff);
}

static int work_right(Desktop *d)
{
	return d->work.x + d->work.width;
}

static void load_places(Desktop *d)
{
	char *path = conf_path("desktop-places");
	GKeyFile *k = g_key_file_new();
	if (g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL)) {
		char **keys = g_key_file_get_keys(k, "Places", NULL, NULL);
		for (char **p = keys; p && *p; p++) {
			char *v = g_key_file_get_string(k, "Places", *p, NULL);
			int dx, dy;
			if (v && sscanf(v, "%d,%d", &dx, &dy) == 2)
				g_hash_table_insert(d->places, g_strdup(*p), place_pack(dx, dy));
			g_free(v);
		}
		g_strfreev(keys);
	}
	g_key_file_free(k);
	g_free(path);
}

/* Written when an icon moves or first finds its place. Files no longer on the desktop
 * are forgotten (disks are kept: they come back). */
static void save_places(Desktop *d)
{
	GHashTable *keep = g_hash_table_new(g_str_hash, g_str_equal);
	for (guint i = 0; i < d->files->len; i++)
		g_hash_table_add(keep, ((Item *)d->files->pdata[i])->key);
	GKeyFile *k = g_key_file_new();
	GHashTableIter it;
	gpointer key, val;
	g_hash_table_iter_init(&it, d->places);
	while (g_hash_table_iter_next(&it, &key, &val)) {
		if (!g_hash_table_contains(keep, key) && !g_str_has_prefix(key, "volume:")) {
			g_hash_table_iter_remove(&it);
			continue;
		}
		int dx, dy;
		place_unpack(val, &dx, &dy);
		char v[32];
		snprintf(v, sizeof v, "%d,%d", dx, dy);
		g_key_file_set_string(k, "Places", key, v);
	}
	g_hash_table_unref(keep);
	char *path = conf_path("desktop-places"), *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_key_file_save_to_file(k, path, NULL);
	g_key_file_free(k);
	g_free(dir);
	g_free(path);
}

static void remember(Desktop *d, Item *it)
{
	g_hash_table_insert(d->places, g_strdup(it->key), place_pack(work_right(d) - (int)it->x, (int)it->y - d->work.y));
}

/* ---- The grid ---- */

static int grid_cols(Desktop *d)
{
	return MAX(1, (d->work.width - EDGE_R) / CELL_W);
}

static int grid_rows(Desktop *d)
{
	return MAX(1, (d->work.height - EDGE_T) / CELL_H);
}

static void cell_pos(Desktop *d, int c, int r, double *x, double *y)
{
	*x = work_right(d) - EDGE_R - (c + 1) * CELL_W;
	*y = d->work.y + EDGE_T + r * CELL_H;
}

static void nearest_cell(Desktop *d, double x, double y, int *c, int *r)
{
	*c = CLAMP((int)lround((work_right(d) - EDGE_R - CELL_W - x) / CELL_W), 0, grid_cols(d) - 1);
	*r = CLAMP((int)lround((y - d->work.y - EDGE_T) / CELL_H), 0, grid_rows(d) - 1);
}

/* The free place nearest (c0, r0), a ring at a time. */
static gboolean free_cell_near(Desktop *d, guint8 *occ, int c0, int r0, int *c, int *r)
{
	int cols = grid_cols(d), rows = grid_rows(d);
	for (int ring = 0; ring < MAX(cols, rows); ring++)
		for (int dc = -ring; dc <= ring; dc++)
			for (int dr = -ring; dr <= ring; dr++) {
				if (MAX(abs(dc), abs(dr)) != ring)
					continue;
				int cc = c0 + dc, rr = r0 + dr;
				if (cc >= 0 && cc < cols && rr >= 0 && rr < rows && !occ[cc * rows + rr]) {
					*c = cc;
					*r = rr;
					return TRUE;
				}
			}
	return FALSE;
}

/* The next free place in the grid's order (down the right-hand column, then the next),
 * taken. With none left, the last place. */
static void next_free(Desktop *d, guint8 *occ, int *at, double *x, double *y)
{
	int rows = grid_rows(d), n = grid_cols(d) * rows;
	while (*at < n && occ[*at])
		(*at)++;
	int k = MIN(*at, n - 1);
	cell_pos(d, k / rows, k % rows, x, y);
	if (*at < n)
		occ[k] = 1;
}

/* ---- What is on it ---- */

static gboolean item_sel(Desktop *d, Item *it)
{
	return it->kind == I_STACK ? g_hash_table_contains(d->chosen_stacks, it->key) : it->e->sel;
}

static void item_set_sel(Desktop *d, Item *it, gboolean on)
{
	if (it->kind != I_STACK)
		it->e->sel = on;
	else if (on)
		g_hash_table_add(d->chosen_stacks, g_strdup(it->key));
	else
		g_hash_table_remove(d->chosen_stacks, it->key);
}

static int stack_group(Entry *e)
{
	if (e->is_dir || e->is_app)
		return -1;
	if (g_str_has_prefix(e->name, "Screen Shot ") || g_str_has_prefix(e->name, "Screenshot"))
		return N_CATS;              /* Screenshots, as Catalina keeps them */
	switch (e->cat) {
	case CAT_FOLDER:
	case CAT_APP:
		return -1;
	case CAT_TEXT:
		return CAT_DOCUMENT;
	default:
		return e->cat;
	}
}

static const char *stack_name(int g)
{
	switch (g) {
	case CAT_DOCUMENT: return "Documents";
	case CAT_PDF: return "PDF Documents";
	case CAT_PICTURE: return "Images";
	case CAT_MUSIC: return "Music";
	case CAT_MOVIE: return "Movies";
	case CAT_SPREADSHEET: return "Spreadsheets";
	case CAT_PRESENTATION: return "Presentations";
	case CAT_ARCHIVE: return "Archives";
	case N_CATS: return "Screenshots";
	default: return "Other";
	}
}

static const char *item_name(Item *it)
{
	return it->kind == I_STACK ? stack_name(it->group) : it->e->name;
}

static void item_free(Item *it)
{
	if (it->members)
		g_ptr_array_unref(it->members);
	if (it->kind == I_VOLUME) {
		Entry *e = it->e;
		g_clear_object(&e->file);
		g_clear_object(&e->info);
		g_clear_object(&e->icon);
		g_free(e->base);
		g_free(e->name);
		g_free(e->key);
		g_free(e->fold);
		g_free(e);
		g_clear_object(&it->mount);
	}
	g_free(it->key);
	g_free(it);
}

static Item *find_key(Desktop *d, const char *key)
{
	for (guint i = 0; key && i < d->order->len; i++)
		if (!strcmp(((Item *)d->order->pdata[i])->key, key))
			return d->order->pdata[i];
	return NULL;
}

/* ---- The disks ---- */

/* What sort of disk a mount is (Finder > Preferences: which show on the desktop and in
 * the sidebar). */
int mount_class(GMount *m)
{
	if (g_mount_is_shadowed(m))
		return MOUNT_SKIP;
	GFile *root = g_mount_get_root(m);
	char *scheme = g_file_get_uri_scheme(root);
	gboolean native = g_file_is_native(root);
	g_object_unref(root);
	if (!native) {
		static const char *const cams[] = {"gphoto2", "mtp", "afc", NULL};
		static const char *const skip[] = {"burn", "cdda", "trash", "recent", "computer", NULL};
		int c = scheme && g_strv_contains(skip, scheme) ? MOUNT_SKIP : scheme && g_strv_contains(cams, scheme) ? MOUNT_EXTERNAL : MOUNT_SERVER;
		g_free(scheme);
		return c;
	}
	g_free(scheme);
	GDrive *dr = g_mount_get_drive(m);
	int c = MOUNT_EXTERNAL;
	if (dr) {
		GIcon *ic = g_drive_get_icon(dr);
		gboolean optical = FALSE;
		if (G_IS_THEMED_ICON(ic))
			for (const char *const *n = g_themed_icon_get_names(G_THEMED_ICON(ic)); n && *n; n++)
				optical |= strstr(*n, "optical") != NULL;
		g_clear_object(&ic);
		if (optical)
			c = MOUNT_DISC;
		else if (!g_drive_is_removable(dr) && !g_drive_is_media_removable(dr))
			c = MOUNT_HARD;
		g_object_unref(dr);
	} else if (!g_mount_can_eject(m) && !g_mount_can_unmount(m))
		c = MOUNT_HARD;
	return c;
}

static Item *vol_item(GFile *root, const char *name, GIcon *icon, GMount *m)
{
	Entry *e = g_new0(Entry, 1);
	e->file = g_object_ref(root);
	GFileInfo *info = g_file_info_new();
	char *base = g_file_get_basename(root);
	g_file_info_set_name(info, base ? base : "/");
	g_file_info_set_display_name(info, name);
	g_file_info_set_file_type(info, G_FILE_TYPE_DIRECTORY);
	g_file_info_set_content_type(info, "inode/directory");
	g_file_info_set_icon(info, icon);
	g_file_info_set_size(info, 0);
	g_file_info_set_is_symlink(info, FALSE);
	g_file_info_set_is_hidden(info, FALSE);
	g_free(base);
	e->info = info;
	e->base = g_strdup_printf("volume:%s", name);
	e->name = g_strdup(name);
	e->key = g_utf8_collate_key_for_filename(name, -1);
	e->fold = g_utf8_casefold(name, -1);
	e->type = g_intern_static_string("inode/directory");
	e->kind = g_intern_static_string("Volume");
	e->icon = g_object_ref(icon);
	e->is_dir = 1;
	e->size = -1;
	e->cat = CAT_FOLDER;
	Item *it = g_new0(Item, 1);
	it->kind = I_VOLUME;
	it->e = e;
	it->mount = m ? g_object_ref(m) : NULL;
	it->key = g_strdup(e->base);
	return it;
}

/* A disk's icon on the desktop (made here, with no folder of its own). */
gboolean desk_is_volume(Entry *e)
{
	return e && !e->owner && e->kind == g_intern_static_string("Volume");
}

static void read_vols(Desktop *d)
{
	/* Chosen disks stay chosen as the list is made again. */
	GHashTable *chosen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (guint i = 0; d->vols && i < d->vols->len; i++) {
		Item *it = d->vols->pdata[i];
		if (it->e->sel)
			g_hash_table_add(chosen, g_strdup(it->key));
	}
	GPtrArray *old = d->vols;
	d->vols = g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
	if (d->show_hard) {
		GFile *root = g_file_new_for_path("/");
		GIcon *hd = icon_for_names("drive-harddisk", "drive-harddisk-system", NULL);
		char *rn = disk_root_name();
		g_ptr_array_add(d->vols, vol_item(root, rn, hd, NULL));
		g_free(rn);
		g_object_unref(hd);
		g_object_unref(root);
	}
	GList *mounts = g_volume_monitor_get_mounts(d->vm);
	for (GList *l = mounts; l; l = l->next) {
		GMount *m = l->data;
		int c = mount_class(m);
		if (!(c == MOUNT_HARD ? d->show_hard : c == MOUNT_EXTERNAL ? d->show_ext : c == MOUNT_DISC ? d->show_disc : c == MOUNT_SERVER && d->show_net))
			continue;
		GFile *r = g_mount_get_root(m);
		const char *p = g_file_peek_path(r);
		if (!p || strcmp(p, "/")) {
			char *name = g_mount_get_name(m);
			GIcon *icon = g_mount_get_icon(m);
			g_ptr_array_add(d->vols, vol_item(r, name, icon, m));
			g_object_unref(icon);
			g_free(name);
		}
		g_object_unref(r);
	}
	g_list_free_full(mounts, g_object_unref);
	for (guint i = 0; i < d->vols->len; i++) {
		Item *it = d->vols->pdata[i];
		it->e->sel = g_hash_table_contains(chosen, it->key);
	}
	g_hash_table_unref(chosen);
	/* (The old ones go last: Quick View may still be showing one; it holds no pointer.) */
	if (old)
		g_ptr_array_unref(old);
}

static void arrange(Desktop *d);
static void publish_icons(Desktop *d);

static void read_vols_and_arrange(Desktop *d)
{
	read_vols(d);
	arrange(d);
}

/* ---- The files ---- */

static gint cmp_name(gconstpointer a, gconstpointer b)
{
	const Item *x = *(Item *const *)a, *y = *(Item *const *)b;
	if (prefs.folders_top_desk && x->kind == I_FILE && y->kind == I_FILE && x->e->is_dir != y->e->is_dir)
		return x->e->is_dir ? -1 : 1;      /* (Keep folders on top: On Desktop) */
	if (x->kind == I_STACK || y->kind == I_STACK)
		return g_utf8_collate(item_name((Item *)x), item_name((Item *)y));
	return g_strcmp0(x->e->key, y->e->key);
}

static int sort_mode;   /* for cmp_sort */

static gint cmp_sort(gconstpointer a, gconstpointer b)
{
	const Item *x = *(Item *const *)a, *y = *(Item *const *)b;
	if (prefs.folders_top_desk && x->kind == I_FILE && y->kind == I_FILE && x->e->is_dir != y->e->is_dir)
		return x->e->is_dir ? -1 : 1;
	int r = 0;
	switch (sort_mode) {
	case DS_KIND:
		r = g_strcmp0(x->e->kind, y->e->kind);
		break;
	case DS_DATE:
		r = (y->e->mtime > x->e->mtime) - (y->e->mtime < x->e->mtime);
		break;
	case DS_SIZE:
		r = (y->e->size > x->e->size) - (y->e->size < x->e->size);
		break;
	case DS_TAGS:
		r = (int)(x->e->tags == 0) - (int)(y->e->tags == 0);
		if (!r)
			r = (int)x->e->tags - (int)y->e->tags;
		break;
	}
	return r ? r : cmp_name(a, b);
}

static gint cmp_newest(gconstpointer a, gconstpointer b)
{
	const Item *x = *(Item *const *)a, *y = *(Item *const *)b;
	return (y->e->mtime > x->e->mtime) - (y->e->mtime < x->e->mtime);
}

/* The folder's rows as Items again (after a change: the Entries come and go with it). */
static void read_files(Desktop *d)
{
	if (d->files)
		g_ptr_array_unref(d->files);
	d->files = g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
	g_hash_table_remove_all(d->by_entry);
	GtkTreeModel *m = GTK_TREE_MODEL(d->store);
	GtkTreeIter iter;
	for (gboolean ok = gtk_tree_model_get_iter_first(m, &iter); ok; ok = gtk_tree_model_iter_next(m, &iter)) {
		Entry *e = row_entry(m, &iter);
		if (!e || e == &dummy_entry || e->dummy || e->header || e->hidden)
			continue;
		Item *it = g_new0(Item, 1);
		it->kind = I_FILE;
		it->e = e;
		it->key = g_strdup(e->base);
		it->group = -1;
		g_ptr_array_add(d->files, it);
		g_hash_table_insert(d->by_entry, e, it);
	}
}

/* ---- The arrangement ---- */

/* The stacks (Use Stacks): each kind with two files or more; a file alone stays as it is. */
static void make_stacks(Desktop *d, GPtrArray *loose)
{
	if (d->stack_items)
		g_ptr_array_unref(d->stack_items);
	d->stack_items = g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
	GPtrArray *groups[N_CATS + 1] = {0};
	for (guint i = 0; i < d->files->len; i++) {
		Item *it = d->files->pdata[i];
		int g = stack_group(it->e);
		if (g < 0) {
			g_ptr_array_add(loose, it);
			continue;
		}
		if (!groups[g])
			groups[g] = g_ptr_array_new();
		g_ptr_array_add(groups[g], it);
	}
	for (int g = 0; g <= N_CATS; g++) {
		if (!groups[g])
			continue;
		if (groups[g]->len < 2) {
			g_ptr_array_add(loose, groups[g]->pdata[0]);
			g_ptr_array_unref(groups[g]);
			continue;
		}
		g_ptr_array_sort(groups[g], cmp_newest);
		Item *s = g_new0(Item, 1);
		s->kind = I_STACK;
		s->group = g;
		s->members = groups[g];
		s->key = g_strdup_printf("stack:%s", stack_name(g));
		g_ptr_array_add(d->stack_items, s);
	}
}

static void request_preview(Entry *e)
{
	if (previews && e->can_thumb && !(e->thumb && e->thumb_size == ICON && !e->thumb_plain) &&
	    (!e->thumb_asked || e->thumb_px != ICON || e->thumb_plain))
		thumbs_request(e, FALSE, ICON);
}

static void try_select_after(Desktop *d);


/* Every icon to its place: the disks first, then the files (or the stacks). With Sort By
 * None an icon keeps the place it was given or moved to (and a new one takes the next
 * free place, and keeps that); Snap to Grid puts each in the nearest free place of the
 * grid; Sort By a key, and Use Stacks, lay them out in that order every time. */
static void arrange(Desktop *d)
{
	if (!d->files || !d->vols || d->work.width <= 0)
		return;
	d->press = NULL;
	d->drop_hl = NULL;
	g_ptr_array_set_size(d->order, 0);
	for (guint i = 0; i < d->vols->len; i++)
		g_ptr_array_add(d->order, d->vols->pdata[i]);
	if (d->use_stacks) {
		GPtrArray *loose = g_ptr_array_new(), *tops = g_ptr_array_new();
		make_stacks(d, loose);
		for (guint i = 0; i < d->stack_items->len; i++)
			g_ptr_array_add(tops, d->stack_items->pdata[i]);
		g_ptr_array_sort(tops, cmp_name);
		g_ptr_array_sort(loose, cmp_name);
		for (guint i = 0; i < tops->len; i++) {
			Item *s = tops->pdata[i];
			g_ptr_array_add(d->order, s);
			if (g_hash_table_contains(d->open_stacks, s->key))   /* an open stack's files follow it */
				for (guint j = 0; j < s->members->len; j++)
					g_ptr_array_add(d->order, s->members->pdata[j]);
		}
		for (guint i = 0; i < loose->len; i++)
			g_ptr_array_add(d->order, loose->pdata[i]);
		g_ptr_array_unref(tops);
		g_ptr_array_unref(loose);
	} else {
		if (d->stack_items) {
			g_ptr_array_unref(d->stack_items);
			d->stack_items = NULL;
		}
		GPtrArray *fs = g_ptr_array_new();
		for (guint i = 0; i < d->files->len; i++)
			g_ptr_array_add(fs, d->files->pdata[i]);
		sort_mode = d->sort;
		g_ptr_array_sort(fs, d->sort <= DS_GRID ? cmp_name : cmp_sort);
		for (guint i = 0; i < fs->len; i++)
			g_ptr_array_add(d->order, fs->pdata[i]);
		g_ptr_array_unref(fs);
	}

	int rows = grid_rows(d), at = 0;
	guint8 *occ = g_new0(guint8, grid_cols(d) * rows);
	gboolean free_places = !d->use_stacks && d->sort <= DS_GRID, snap = d->sort == DS_GRID, saved = FALSE;
	if (free_places) {
		GPtrArray *later = g_ptr_array_new();
		for (guint i = 0; i < d->order->len; i++) {
			Item *it = d->order->pdata[i];
			gpointer p = it->kind == I_FILE ? g_hash_table_lookup(d->pending, it->e->base) : NULL;
			gboolean pend = p != NULL;
			if (!p)
				p = g_hash_table_lookup(d->places, it->key);
			if (!p) {
				g_ptr_array_add(later, it);
				continue;
			}
			int dx, dy, c, r, fc, fr;
			place_unpack(p, &dx, &dy);
			it->x = CLAMP(work_right(d) - dx, d->work.x, work_right(d) - CELL_W);
			it->y = CLAMP(d->work.y + dy, d->work.y, d->work.y + MAX(0, d->work.height - CELL_H));
			nearest_cell(d, it->x, it->y, &c, &r);
			if ((snap || pend) && free_cell_near(d, occ, c, r, &fc, &fr)) {
				double nx, ny;
				cell_pos(d, fc, fr, &nx, &ny);
				if (snap || fc != c || fr != r) {   /* (dropped onto a place that's taken: the next free one) */
					it->x = nx;
					it->y = ny;
				}
				occ[fc * rows + fr] = 1;
			} else
				occ[c * rows + r] = 1;
			if (pend) {
				g_hash_table_remove(d->pending, it->e->base);
				remember(d, it);
				saved = TRUE;
			} else if (snap && place_pack(work_right(d) - (int)it->x, (int)it->y - d->work.y) != p) {
				remember(d, it);
				saved = TRUE;
			}
		}
		for (guint i = 0; i < later->len; i++) {
			Item *it = later->pdata[i];
			next_free(d, occ, &at, &it->x, &it->y);
			remember(d, it);       /* given a place: it keeps it, whatever comes after */
			saved = TRUE;
		}
		g_ptr_array_unref(later);
	} else
		for (guint i = 0; i < d->order->len; i++) {
			Item *it = d->order->pdata[i];
			next_free(d, occ, &at, &it->x, &it->y);
		}
	g_free(occ);
	if (saved)
		save_places(d);
	/* Pictures' previews: only for the icons showing (a closed stack's top one). */
	for (guint i = 0; i < d->order->len; i++) {
		Item *it = d->order->pdata[i];
		if (it->kind == I_FILE)
			request_preview(it->e);
		else if (it->kind == I_STACK)
			request_preview(((Item *)it->members->pdata[0])->e);
	}
	gtk_widget_queue_draw(d->area);
	publish_icons(d);
	try_select_after(d);
}

/* ---- Drawing ---- */

static double icon_x(Item *it)
{
	return label_right ? it->x + 4 : it->x + (CELL_W - ICON) / 2.0;
}

static double icon_y(Item *it)
{
	return label_right ? it->y + (CELL_H - ICON) / 2.0 : it->y + TOP_PAD;
}

/* Where a name goes: under its icon, centred; or at its right, its lines centred on it. */
static double label_x(Item *it)
{
	return label_right ? icon_x(it) + ICON + 6 : it->x + (CELL_W - LABEL_W) / 2.0;
}

static PangoLayout *label_layout(Desktop *d, Item *it, gboolean full)
{
	/* (A file's name without its extension, when Finder Preferences hides them.) */
	pango_layout_set_text(d->layout, item_name(it), it->kind == I_FILE ? entry_label_len(it->e) : -1);
	pango_layout_set_height(d->layout, full ? -6 : -2);   /* chosen: all of a long name */
	return d->layout;
}

static double label_y(Desktop *d, Item *it, gboolean full)
{
	if (!label_right)
		return icon_y(it) + ICON + LABEL_GAP;
	int lw, lh;
	pango_layout_get_pixel_size(label_layout(d, it, full), &lw, &lh);
	return it->y + (CELL_H - lh) / 2.0;
}

static void icon_rect(Item *it, GdkRectangle *r)
{
	r->x = (int)icon_x(it) - 4;
	r->y = (int)icon_y(it) - 4;
	r->width = r->height = ICON + 8;
}

static void label_rect(Desktop *d, Item *it, gboolean full, GdkRectangle *r)
{
	PangoRectangle log;
	double ly = label_y(d, it, full);
	pango_layout_get_pixel_extents(label_layout(d, it, full), NULL, &log);
	r->x = (int)label_x(it) + log.x - 6;
	r->y = (int)ly + log.y - 1;
	r->width = log.width + 12;
	r->height = log.height + 3;
}

/* All an icon may cover (with its name in full, and its shadow). */
static void item_area(Desktop *d, Item *it, GdkRectangle *r)
{
	GdkRectangle a, b;
	icon_rect(it, &a);
	label_rect(d, it, TRUE, &b);
	gdk_rectangle_union(&a, &b, r);
	r->x -= 3;
	r->y -= 3;
	r->width += 6;
	r->height += 6;
}

static void redraw_item(Desktop *d, Item *it)
{
	if (!it)
		return;
	GdkRectangle r;
	item_area(d, it, &r);
	gtk_widget_queue_draw_area(d->area, r.x, r.y, r.width, r.height);
}

static gboolean in_rect(GdkRectangle *r, double x, double y)
{
	return x >= r->x && y >= r->y && x < r->x + r->width && y < r->y + r->height;
}

/* Where the icons are, for the compositor (_G4_DESKTOP_ICONS on this window: x, y,
 * width, height for each, in the screen's pixels): a Control-drag on the desktop's empty
 * space turns the cube, one on an icon adds it to the selection. */
static void publish_icons(Desktop *d)
{
	GdkWindow *gw = d->win ? gtk_widget_get_window(d->win) : NULL;
	if (!gw)
		return;
	Display *x = GDK_WINDOW_XDISPLAY(gw);
	long *v = g_new(long, 4 * (d->order->len + 1));
	guint n = 0;
	for (guint i = 0; i < d->order->len; i++) {
		GdkRectangle a, b, r;
		icon_rect(d->order->pdata[i], &a);
		label_rect(d, d->order->pdata[i], TRUE, &b);
		gdk_rectangle_union(&a, &b, &r);
		v[n++] = r.x;
		v[n++] = r.y;
		v[n++] = r.width;
		v[n++] = r.height;
	}
	XChangeProperty(x, GDK_WINDOW_XID(gw), XInternAtom(x, "_G4_DESKTOP_ICONS", False), XA_CARDINAL, 32,
			PropModeReplace, (unsigned char *)v, (int)n);
	g_free(v);
}

static Item *hit(Desktop *d, double x, double y)
{
	for (int i = (int)d->order->len - 1; i >= 0; i--) {
		Item *it = d->order->pdata[i];
		GdkRectangle a, b;
		icon_rect(it, &a);
		label_rect(d, it, item_sel(d, it), &b);
		if (in_rect(&a, x, y) || in_rect(&b, x, y))
			return it;
	}
	return NULL;
}

/* The wallpaper as g4-shell put it on the root window, where this window is. */
static void paint_wall(Desktop *d, cairo_t *cr)
{
	if (!d->wall) {
		set_rgb(cr, 0x2b5d8c, 1);
		cairo_paint(cr);
		return;
	}
	GdkDisplay *dpy = gdk_display_get_default();
	int ox = 0, oy = 0;
	GdkWindow *gw = gtk_widget_get_window(d->win);
	if (gw)
		gdk_window_get_origin(gw, &ox, &oy);
	gdk_x11_display_error_trap_push(dpy);   /* (the picture may go as g4-shell changes it) */
	cairo_set_source_surface(cr, d->wall, -ox, -oy);
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_REPEAT);
	cairo_paint(cr);
	gdk_x11_display_error_trap_pop_ignored(dpy);
}

static void draw_picture(cairo_t *cr, Entry *e, double x, double y, double alpha)
{
	cairo_surface_t *s = previews && e->thumb && e->thumb_size == ICON && !e->thumb_plain ? e->thumb : icon_surface(e->icon, ICON);
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	cairo_set_source_surface(cr, s, x + (ICON - w) / 2.0, y + ICON - h);
	cairo_paint_with_alpha(cr, alpha);
}

static gboolean dark_theme(void)
{
	double r = (C_BG >> 16 & 255) / 255.0, g = (C_BG >> 8 & 255) / 255.0, b = (C_BG & 255) / 255.0;
	return .3 * r + .59 * g + .11 * b < .5;
}

static void draw_stack(Desktop *d, cairo_t *cr, Item *s, double x, double y)
{
	gboolean dark = dark_theme();
	if (g_hash_table_contains(d->open_stacks, s->key)) {
		/* Open: a box with an arrow pointing down at its files (Catalina's). */
		double bw = 54, bh = 42, bx = x + (ICON - bw) / 2, by = y + (ICON - bh) / 2 + 6, cx = x + ICON / 2.0, cy = by + bh / 2;
		rounded(cr, bx, by, bw, bh, 7);
		if (dark)
			cairo_set_source_rgba(cr, .12, .12, .13, .55);
		else
			cairo_set_source_rgba(cr, .94, .94, .95, .9);
		cairo_fill_preserve(cr);
		cairo_set_line_width(cr, 1.5);
		if (dark)
			cairo_set_source_rgba(cr, 1, 1, 1, .9);
		else
			cairo_set_source_rgba(cr, 0, 0, 0, .25);
		cairo_stroke(cr);
		cairo_move_to(cr, cx - 9, cy - 5);
		cairo_line_to(cr, cx + 9, cy - 5);
		cairo_line_to(cr, cx, cy + 6);
		cairo_close_path(cr);
		if (dark)
			cairo_set_source_rgba(cr, 1, 1, 1, .95);
		else
			cairo_set_source_rgba(cr, .24, .24, .26, .85);
		cairo_fill(cr);
		return;
	}
	/* Closed: its newest file, on a little pile of pages. */
	double cx = x + ICON / 2.0, cy = y + ICON / 2.0 + 4;
	for (int k = 0; k < 2; k++) {
		cairo_save(cr);
		cairo_translate(cr, cx, cy);
		cairo_rotate(cr, k ? .09 : -.07);
		cairo_rectangle(cr, -25, -21, 50, 42);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill_preserve(cr);
		cairo_set_line_width(cr, 1);
		cairo_set_source_rgba(cr, 0, 0, 0, .3);
		cairo_stroke(cr);
		cairo_restore(cr);
	}
	draw_picture(cr, ((Item *)s->members->pdata[0])->e, x, y + 2, 1);
}

static void draw_item(Desktop *d, cairo_t *cr, Item *it)
{
	double x = icon_x(it), y = icon_y(it);
	gboolean sel = item_sel(d, it);
	if (sel || it == d->drop_hl) {
		rounded(cr, x - 4, y - 4, ICON + 8, ICON + 8, 6);
		cairo_set_source_rgba(cr, 0, 0, 0, it == d->drop_hl ? .4 : .28);
		cairo_fill_preserve(cr);
		cairo_set_line_width(cr, 1);
		cairo_set_source_rgba(cr, 1, 1, 1, it == d->drop_hl ? .6 : .18);
		cairo_stroke(cr);
	}
	if (it->kind == I_STACK)
		draw_stack(d, cr, it, x, y);
	else
		draw_picture(cr, it->e, x, y, 1);

	if (d->rename_key && !strcmp(d->rename_key, it->key))
		return;                      /* (its name is in the box being typed in) */
	double lx = label_x(it), ly = label_y(d, it, sel);
	PangoLayout *l = label_layout(d, it, sel);
	if (sel) {
		/* Chosen: the name on a rounded band of the accent colour (grey when the
		 * desktop isn't the window in front). */
		PangoLayoutIter *li = pango_layout_get_iter(l);
		do {
			PangoRectangle log;
			pango_layout_iter_get_line_extents(li, NULL, &log);
			double bx = lx + log.x / (double)PANGO_SCALE - 5, by = ly + log.y / (double)PANGO_SCALE, bw = log.width / (double)PANGO_SCALE + 10,
			       bh = log.height / (double)PANGO_SCALE + 1;
			rounded(cr, bx, by, bw, bh, bh / 2);
			if (d->focused)
				set_rgb(cr, C_ACCENT, 1);
			else
				cairo_set_source_rgba(cr, .38, .38, .41, .9);
			cairo_fill(cr);
		} while (pango_layout_iter_next_line(li));
		pango_layout_iter_free(li);
	} else {
		/* White, with a soft dark shadow so it reads on any wallpaper (Light or Dark). */
		static const double sh[][3] = {{0, 1, .5}, {.7, 1.4, .2}, {-.7, 1.4, .2}, {0, 2, .18}, {0, .3, .12}};
		for (guint k = 0; k < G_N_ELEMENTS(sh); k++) {
			cairo_move_to(cr, lx + sh[k][0], ly + sh[k][1]);
			cairo_set_source_rgba(cr, 0, 0, 0, sh[k][2]);
			pango_cairo_show_layout(cr, l);
		}
	}
	cairo_move_to(cr, lx, ly);
	cairo_set_source_rgb(cr, 1, 1, 1);
	pango_cairo_show_layout(cr, l);
}

static void band_rect(Desktop *d, GdkRectangle *r)
{
	r->x = (int)MIN(d->bx0, d->bx1);
	r->y = (int)MIN(d->by0, d->by1);
	r->width = (int)fabs(d->bx1 - d->bx0) + 1;
	r->height = (int)fabs(d->by1 - d->by0) + 1;
}

static gboolean on_draw(GtkWidget *a, cairo_t *cr, Desktop *d)
{
	GdkRectangle clip;
	if (!gdk_cairo_get_clip_rectangle(cr, &clip)) {
		clip.x = clip.y = 0;
		clip.width = gtk_widget_get_allocated_width(a);
		clip.height = gtk_widget_get_allocated_height(a);
	}
	paint_wall(d, cr);
	for (guint i = 0; i < d->order->len; i++) {
		Item *it = d->order->pdata[i];
		GdkRectangle r;
		item_area(d, it, &r);
		if (gdk_rectangle_intersect(&r, &clip, NULL))
			draw_item(d, cr, it);
	}
	if (d->banding) {
		GdkRectangle b;
		band_rect(d, &b);
		cairo_rectangle(cr, b.x + .5, b.y + .5, b.width - 1, b.height - 1);
		cairo_set_source_rgba(cr, .85, .85, .88, .25);
		cairo_fill_preserve(cr);
		cairo_set_line_width(cr, 1);
		cairo_set_source_rgba(cr, 1, 1, 1, .7);
		cairo_stroke(cr);
	}
	return TRUE;
}

/* ---- Choosing ---- */

static void selection_changed(Desktop *d)
{
	quickview_update(d->w);
}

static void set_cursor(Desktop *d, Item *it)
{
	g_free(d->cursor);
	d->cursor = it ? g_strdup(it->key) : NULL;
}

static void select_none(Desktop *d)
{
	for (guint i = 0; i < d->order->len; i++) {
		Item *it = d->order->pdata[i];
		if (item_sel(d, it)) {
			item_set_sel(d, it, FALSE);
			redraw_item(d, it);
		}
	}
	for (guint i = 0; i < d->files->len; i++)        /* (the files in closed stacks too) */
		((Item *)d->files->pdata[i])->e->sel = 0;
	g_hash_table_remove_all(d->chosen_stacks);
}

static void select_only(Desktop *d, Item *it)
{
	select_none(d);
	item_set_sel(d, it, TRUE);
	redraw_item(d, it);
	set_cursor(d, it);
	selection_changed(d);
}

/* What's chosen, as Files' windows give it: each file once (a chosen stack: its files). */
GList *desk_selected(Desktop *d)
{
	GList *l = NULL;
	for (guint i = 0; i < d->order->len; i++) {
		Item *it = d->order->pdata[i];
		if (it->kind == I_STACK) {
			if (item_sel(d, it))
				for (guint j = 0; j < it->members->len; j++) {
					Entry *e = ((Item *)it->members->pdata[j])->e;
					if (!e->sel)
						l = g_list_append(l, e);
				}
		} else if (it->e->sel)
			l = g_list_append(l, it->e);
	}
	return l;
}

void desk_select_files(Desktop *d, GList *files)
{
	select_none(d);
	Item *first = NULL;
	for (guint i = 0; i < d->order->len; i++) {
		Item *it = d->order->pdata[i];
		gboolean want = FALSE;
		if (it->kind == I_STACK) {
			if (!g_hash_table_contains(d->open_stacks, it->key))   /* a file in a closed stack: the stack */
				for (guint j = 0; j < it->members->len && !want; j++)
					for (GList *f = files; f && !want; f = f->next)
						want = g_file_equal(((Item *)it->members->pdata[j])->e->file, f->data);
		} else
			for (GList *f = files; f && !want; f = f->next)
				want = g_file_equal(it->e->file, f->data);
		if (want) {
			item_set_sel(d, it, TRUE);
			redraw_item(d, it);
			if (!first)
				first = it;
		}
	}
	set_cursor(d, first);
	selection_changed(d);
}

void desk_select_all(Desktop *d)
{
	for (guint i = 0; i < d->order->len; i++) {
		Item *it = d->order->pdata[i];
		item_set_sel(d, it, TRUE);
	}
	gtk_widget_queue_draw(d->area);
	selection_changed(d);
}

static void toggle_stack(Desktop *d, Item *s)
{
	if (g_hash_table_contains(d->open_stacks, s->key)) {
		g_hash_table_remove(d->open_stacks, s->key);
		for (guint j = 0; j < s->members->len; j++)
			((Item *)s->members->pdata[j])->e->sel = 0;
	} else
		g_hash_table_add(d->open_stacks, g_strdup(s->key));
	arrange(d);
}

static void open_chosen(Desktop *d)
{
	GList *sel = desk_selected(d);
	if (sel)
		win_open(d->w, sel, TRUE);
	g_list_free(sel);
}

static Item *item_of_entry(Desktop *d, Entry *e)
{
	for (guint i = 0; i < d->order->len; i++)
		if (((Item *)d->order->pdata[i])->e == e)
			return d->order->pdata[i];
	return NULL;
}

/* Command-Delete: files to the Trash, disks ejected (as dragging them there does). */
static void trash_or_eject(Desktop *d)
{
	GList *sel = desk_selected(d), *files = NULL;
	for (GList *l = sel; l; l = l->next) {
		Entry *e = l->data;
		if (desk_is_volume(e)) {
			Item *it = item_of_entry(d, e);
			if (it && it->mount)
				ops_eject_mount(GTK_WINDOW(d->win), it->mount);
		} else
			files = g_list_append(files, g_object_ref(e->file));
	}
	if (files)
		ops_run(GTK_WINDOW(d->win), OP_TRASH, files, NULL);
	g_list_free_full(files, g_object_unref);
	g_list_free(sel);
}

static void eject_chosen(Desktop *d)
{
	GList *sel = desk_selected(d);
	for (GList *l = sel; l; l = l->next) {
		Item *it = desk_is_volume(l->data) ? item_of_entry(d, l->data) : NULL;
		if (it && it->mount)
			ops_eject_mount(GTK_WINDOW(d->win), it->mount);
	}
	g_list_free(sel);
}

/* ---- Renaming, in place under the icon ---- */

static void end_rename(Desktop *d, gboolean commit)
{
	if (!d->rename_key)
		return;
	char *key = d->rename_key;
	d->rename_key = NULL;
	Item *it = find_key(d, key);
	if (commit && it && it->kind == I_FILE) {
		const char *text = gtk_entry_get_text(GTK_ENTRY(d->rename));
		char *shown = entry_label(it->e);
		gboolean same = !strcmp(text, shown);
		g_free(shown);
		/* (The name it will have: an extension kept or changed, as asked.) */
		char *final = *text && !same && !strchr(text, '/') ? prefs_rename_name(GTK_WINDOW(d->win), it->e->file, text) : NULL;
		if (final) {
			/* The icon stays where it is under its new name. */
			gpointer p = g_hash_table_lookup(d->places, key);
			if (p) {
				g_hash_table_insert(d->pending, g_strdup(final), p);
				save_places(d);
			}
			ops_rename(GTK_WINDOW(d->win), it->e->file, final);
			g_free(final);
		}
	}
	gtk_widget_hide(d->rename);
	gtk_widget_grab_focus(d->area);
	redraw_item(d, find_key(d, key));
	g_free(key);
}

void desk_rename(Desktop *d)
{
	GList *sel = desk_selected(d);
	Item *it = sel && !sel->next ? item_of_entry(d, sel->data) : NULL;
	g_list_free(sel);
	if (!it || it->kind != I_FILE || it->e->is_app)
		return;
	end_rename(d, TRUE);
	d->rename_key = g_strdup(it->key);
	char *shown = entry_label(it->e);
	gtk_entry_set_text(GTK_ENTRY(d->rename), shown);
	int w = LABEL_W + 44;
	gtk_widget_set_size_request(d->rename, w, -1);
	if (label_right)
		gtk_fixed_move(GTK_FIXED(d->fixed), d->rename, (int)label_x(it) - 4, (int)(it->y + CELL_H / 2.0 - 13));
	else
		gtk_fixed_move(GTK_FIXED(d->fixed), d->rename, (int)(it->x + (CELL_W - w) / 2.0), (int)(icon_y(it) + ICON + LABEL_GAP - 3));
	gtk_widget_show(d->rename);
	gtk_widget_grab_focus(d->rename);
	redraw_item(d, it);
	/* The name chosen without its extension, as the Mac does. */
	const char *n = shown, *dot = strrchr(n, '.');
	int end = !it->e->is_dir && dot && dot != n ? (int)g_utf8_pointer_to_offset(n, dot) : -1;
	gtk_editable_select_region(GTK_EDITABLE(d->rename), 0, end);
	g_free(shown);
}

static void on_rename_activate(GtkEntry *en, Desktop *d)
{
	(void)en;
	end_rename(d, TRUE);
}

static gboolean on_rename_key(GtkWidget *w, GdkEventKey *e, Desktop *d)
{
	(void)w;
	if (e->keyval == GDK_KEY_Escape) {
		end_rename(d, FALSE);
		return TRUE;
	}
	return FALSE;
}

static gboolean on_rename_focus_out(GtkWidget *w, GdkEventFocus *e, Desktop *d)
{
	(void)w;
	(void)e;
	end_rename(d, TRUE);
	return FALSE;
}

/* ---- After a change: new things chosen (and a new folder named) ---- */

static void try_select_after(Desktop *d)
{
	Win *w = d->w;
	if (!w->select_after)
		return;
	GFile *first = w->select_after->data;
	gboolean present = FALSE;
	for (guint i = 0; i < d->files->len && !present; i++)
		present = g_file_equal(((Item *)d->files->pdata[i])->e->file, first);
	if (!present)
		return;
	GList *files = w->select_after;
	w->select_after = NULL;
	desk_select_files(d, files);
	g_list_free_full(files, g_object_unref);
	if (w->rename_after) {
		w->rename_after = FALSE;
		desk_rename(d);
	}
}

static void put_pending(Desktop *d, GList *files, double x, double y)
{
	int k = 0;
	for (GList *l = files; l; l = l->next, k++) {
		char *base = g_file_get_basename(l->data);
		gboolean here = FALSE;     /* a name already on the desktop isn't moved (a copy gets another) */
		for (guint i = 0; i < d->files->len && !here; i++)
			here = !strcmp(((Item *)d->files->pdata[i])->e->base, base);
		if (here) {
			g_free(base);
			continue;
		}
		double px = x - CELL_W / 2.0, py = y - TOP_PAD - ICON / 2.0 + k * CELL_H;
		g_hash_table_insert(d->pending, base, place_pack(work_right(d) - (int)px, (int)py - d->work.y));
	}
}

void desk_after_op(GFile *dir, GList *created, gboolean rename)
{
	Desktop *d = desk;
	if (!d || !dir || !g_file_equal(dir, d->dir))
		return;
	Win *w = d->w;
	g_list_free_full(w->select_after, g_object_unref);
	w->select_after = NULL;
	for (GList *c = created; c; c = c->next)
		w->select_after = g_list_append(w->select_after, g_object_ref(c->data));
	/* (Named in place only when made from the desktop itself, not by a window showing
	 * the Desktop folder: that window names it.) */
	w->rename_after = rename && d->name_new;
	d->name_new = FALSE;
	if (d->menu_point) {     /* made from the empty desktop's menu: where it was opened */
		put_pending(d, created, d->menu_x, d->menu_y);
		d->menu_point = FALSE;
	}
	loader_refresh_soon(d->loader);
	try_select_after(d);
}

/* ---- The pointer ---- */

static gboolean on_press(GtkWidget *a, GdkEventButton *ev, Desktop *d)
{
	gtk_widget_grab_focus(a);
	if (d->rename_key)
		end_rename(d, TRUE);
	if (ev->type != GDK_BUTTON_PRESS && ev->type != GDK_2BUTTON_PRESS)
		return TRUE;
	Item *it = hit(d, ev->x, ev->y);
	gboolean mod = (ev->state & (CMD_MASK | GDK_SHIFT_MASK)) != 0;
	if (ev->type == GDK_2BUTTON_PRESS) {
		if (ev->button == 1 && it && it->kind != I_STACK)
			open_chosen(d);
		return TRUE;
	}
	if (ev->button == 1) {
		d->menu_point = FALSE;
		if (it && it->kind == I_STACK && !mod) {     /* a stack opens (or closes) at a click */
			select_none(d);
			set_cursor(d, it);
			toggle_stack(d, it);
			selection_changed(d);
			return TRUE;
		}
		if (it) {
			d->was_chosen = item_sel(d, it);
			if (mod) {
				item_set_sel(d, it, !d->was_chosen);
				redraw_item(d, it);
				selection_changed(d);
			} else if (!d->was_chosen)
				select_only(d, it);
			set_cursor(d, it);
			d->press = it;
			d->pressing = TRUE;
			d->toggling = mod;
			d->px = ev->x;
			d->py = ev->y;
		} else {
			if (!mod) {
				select_none(d);
				selection_changed(d);
			}
			d->banding = TRUE;
			d->bx0 = d->bx1 = ev->x;
			d->by0 = d->by1 = ev->y;
			if (!d->band_before)
				d->band_before = g_hash_table_new(NULL, NULL);
			g_hash_table_remove_all(d->band_before);
			for (guint i = 0; i < d->order->len; i++)
				if (item_sel(d, d->order->pdata[i]))
					g_hash_table_add(d->band_before, d->order->pdata[i]);
		}
		return TRUE;
	}
	if (ev->button == 3) {
		if (it) {
			if (!item_sel(d, it))
				select_only(d, it);
			d->menu_point = FALSE;
			win_popup_menu(d->w, (GdkEvent *)ev, TRUE);
		} else {
			select_none(d);
			selection_changed(d);
			d->menu_point = TRUE;
			d->menu_x = ev->x;
			d->menu_y = ev->y;
			win_popup_menu(d->w, (GdkEvent *)ev, FALSE);
		}
		return TRUE;
	}
	return FALSE;
}

static gboolean on_motion(GtkWidget *a, GdkEventMotion *ev, Desktop *d)
{
	if (d->pressing && d->press && gtk_drag_check_threshold(a, (int)d->px, (int)d->py, (int)ev->x, (int)ev->y)) {
		d->pressing = FALSE;
		if (!item_sel(d, d->press))
			return TRUE;
		GtkTargetList *tl = gtk_target_list_new(uri_targets, n_uri_targets);
		gtk_drag_begin_with_coordinates(a, tl, GDK_ACTION_COPY | GDK_ACTION_MOVE | GDK_ACTION_LINK, 1, (GdkEvent *)ev, (int)d->px,
						(int)d->py);
		gtk_target_list_unref(tl);
		return TRUE;
	}
	if (d->banding) {
		GdkRectangle old, now;
		band_rect(d, &old);
		d->bx1 = ev->x;
		d->by1 = ev->y;
		band_rect(d, &now);
		gboolean changed = FALSE;
		for (guint i = 0; i < d->order->len; i++) {
			Item *it = d->order->pdata[i];
			GdkRectangle ir, lr;
			icon_rect(it, &ir);
			label_rect(d, it, FALSE, &lr);
			gboolean want = gdk_rectangle_intersect(&now, &ir, NULL) || gdk_rectangle_intersect(&now, &lr, NULL) ||
					g_hash_table_contains(d->band_before, it);
			if (want != item_sel(d, it)) {
				item_set_sel(d, it, want);
				redraw_item(d, it);
				changed = TRUE;
				if (want)
					set_cursor(d, it);
			}
		}
		GdkRectangle u;
		gdk_rectangle_union(&old, &now, &u);
		gtk_widget_queue_draw_area(a, u.x - 1, u.y - 1, u.width + 2, u.height + 2);
		if (changed)
			selection_changed(d);
	}
	return TRUE;
}

static gboolean on_release(GtkWidget *a, GdkEventButton *ev, Desktop *d)
{
	(void)a;
	if (ev->button != 1)
		return FALSE;
	/* A click on one of several chosen (not a drag): only that one. */
	if (d->pressing && d->press && !d->toggling && d->was_chosen)
		select_only(d, d->press);
	d->pressing = FALSE;
	if (d->banding) {
		GdkRectangle b;
		band_rect(d, &b);
		d->banding = FALSE;
		gtk_widget_queue_draw_area(d->area, b.x - 1, b.y - 1, b.width + 2, b.height + 2);
	}
	return TRUE;
}

/* ---- Dragging: icons from here (to a Files window, the Dock, a folder, the desktop
 * itself), and files onto it ---- */

static void on_drag_begin(GtkWidget *a, GdkDragContext *ctx, Desktop *d)
{
	(void)a;
	GList *sel = desk_selected(d);
	g_list_free_full(dnd_own, g_object_unref);
	dnd_own = NULL;
	for (GList *l = sel; l; l = l->next)
		dnd_own = g_list_append(dnd_own, g_object_ref(((Entry *)l->data)->file));
	Item *it = d->press;
	if (it) {
		cairo_surface_t *icon = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, ICON, ICON);
		cairo_t *cr = cairo_create(icon);
		Entry *e = it->kind == I_STACK ? ((Item *)it->members->pdata[0])->e : it->e;
		draw_picture(cr, e, 0, 0, .75);
		guint n = g_list_length(sel);
		if (n > 1) {
			char t[16];
			snprintf(t, sizeof t, "%u", n);
			cairo_select_font_face(cr, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
			cairo_set_font_size(cr, 11);
			cairo_text_extents_t te;
			cairo_text_extents(cr, t, &te);
			double bw = MAX(18, te.width + 10);
			rounded(cr, ICON - bw, 0, bw, 18, 9);
			cairo_set_source_rgb(cr, .9, .1, .1);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_move_to(cr, ICON - bw + (bw - te.width) / 2 - te.x_bearing, 13);
			cairo_show_text(cr, t);
		}
		cairo_destroy(cr);
		cairo_surface_set_device_offset(icon, -(d->px - icon_x(it)), -(d->py - icon_y(it)));
		gtk_drag_set_icon_surface(ctx, icon);
		cairo_surface_destroy(icon);
	}
	g_list_free(sel);
}

static void on_drag_data_get(GtkWidget *a, GdkDragContext *ctx, GtkSelectionData *data, guint info, guint time, Desktop *d)
{
	(void)a;
	(void)ctx;
	(void)info;
	(void)time;
	(void)d;
	dnd_set_uris(data, dnd_own);
}

static void on_drag_end(GtkWidget *a, GdkDragContext *ctx, Desktop *d)
{
	(void)a;
	(void)ctx;
	(void)d;
	g_list_free_full(dnd_own, g_object_unref);
	dnd_own = NULL;
}

/* A folder or disk a drop goes into (not one of those being dragged). */
static Item *folder_at(Desktop *d, int x, int y)
{
	Item *it = hit(d, x, y);
	if (!it || it->kind == I_STACK || !it->e->is_dir || (dnd_own && item_sel(d, it)))
		return NULL;
	return it;
}

static void set_drop_hl(Desktop *d, Item *it)
{
	if (it == d->drop_hl)
		return;
	redraw_item(d, d->drop_hl);
	d->drop_hl = it;
	redraw_item(d, it);
}

static gboolean self_drag(Desktop *d, GdkDragContext *ctx)
{
	return gtk_drag_get_source_widget(ctx) == d->area;
}

/* The chosen icons moved by (dx, dy) on the desktop itself: no file moves. With Sort By
 * a key or Use Stacks the desktop keeps its order, and they go back. */
static void move_chosen(Desktop *d, double dx, double dy)
{
	if (d->use_stacks || d->sort > DS_GRID) {
		gtk_widget_queue_draw(d->area);
		return;
	}
	for (guint i = 0; i < d->order->len; i++) {
		Item *it = d->order->pdata[i];
		if (it->kind == I_STACK || !item_sel(d, it))
			continue;
		it->x = CLAMP(it->x + dx, d->work.x, work_right(d) - CELL_W);
		it->y = CLAMP(it->y + dy, d->work.y, d->work.y + MAX(0, d->work.height - CELL_H));
		remember(d, it);
	}
	save_places(d);
	arrange(d);
}

/* (Connected before drop_setup's: a drag within the desktop that isn't into a folder
 * is handled here and goes no further.) */
static gboolean on_drag_motion_own(GtkWidget *a, GdkDragContext *ctx, int x, int y, guint time, Desktop *d)
{
	(void)a;
	if (!self_drag(d, ctx) || folder_at(d, x, y))
		return FALSE;
	set_drop_hl(d, NULL);
	gdk_drag_status(ctx, GDK_ACTION_MOVE, time);
	return TRUE;
}

static gboolean on_drag_drop_own(GtkWidget *a, GdkDragContext *ctx, int x, int y, guint time, Desktop *d)
{
	(void)a;
	if (self_drag(d, ctx) && !folder_at(d, x, y)) {
		move_chosen(d, x - d->px, y - d->py);
		gtk_drag_finish(ctx, TRUE, FALSE, time);
		return TRUE;
	}
	d->drop_pending = !folder_at(d, x, y);   /* onto the desktop: the files go where they were dropped */
	d->drop_x = x;
	d->drop_y = y;
	return FALSE;
}

static void on_drag_received_own(GtkWidget *a, GdkDragContext *ctx, int x, int y, GtkSelectionData *data, guint info, guint time,
				 Desktop *d)
{
	(void)a;
	(void)ctx;
	(void)x;
	(void)y;
	(void)info;
	(void)time;
	if (!d->drop_pending)
		return;
	d->drop_pending = FALSE;
	GList *files = dnd_files(data);
	put_pending(d, files, d->drop_x, d->drop_y);
	g_list_free_full(files, g_object_unref);
}

static GFile *drop_dest(GtkWidget *w, int x, int y, gpointer p)
{
	(void)w;
	Desktop *d = p;
	Item *it = folder_at(d, x, y);
	return g_object_ref(it ? it->e->file : d->dir);
}

static void drop_highlight(GtkWidget *w, int x, int y, gboolean on, gpointer p)
{
	(void)w;
	Desktop *d = p;
	set_drop_hl(d, on ? folder_at(d, x, y) : NULL);
}

/* ---- The keyboard ---- */

static void move_cursor(Desktop *d, double dx, double dy, gboolean extend)
{
	Item *cur = find_key(d, d->cursor);
	if (!cur) {
		if (d->order->len)
			select_only(d, d->order->pdata[0]);
		return;
	}
	double cx = cur->x + CELL_W / 2.0, cy = cur->y + CELL_H / 2.0, best_score = 1e9;
	Item *best = NULL;
	for (guint i = 0; i < d->order->len; i++) {
		Item *it = d->order->pdata[i];
		if (it == cur)
			continue;
		double ox = it->x + CELL_W / 2.0 - cx, oy = it->y + CELL_H / 2.0 - cy;
		double along = ox * dx + oy * dy, across = fabs(ox * dy - oy * dx);
		if (along < 1)
			continue;
		double score = along + 2 * across;
		if (score < best_score) {
			best_score = score;
			best = it;
		}
	}
	if (!best)
		return;
	if (extend) {
		item_set_sel(d, best, TRUE);
		redraw_item(d, best);
		set_cursor(d, best);
		selection_changed(d);
	} else
		select_only(d, best);
}

/* Typing a name chooses the first icon it begins (a pause of a second starts afresh:
 * the key events' own times tell, so no timer runs). */
static void type_ahead(Desktop *d, gunichar c, guint32 time)
{
	if (!d->typed_time || time - d->typed_time > 1000)
		d->typed[0] = 0;
	d->typed_time = time;
	char u[8];
	int n = g_unichar_to_utf8(c, u);
	size_t len = strlen(d->typed);
	if (len + n >= sizeof d->typed)
		return;
	memcpy(d->typed + len, u, n);
	d->typed[len + n] = 0;
	char *want = g_utf8_casefold(d->typed, -1);
	for (guint i = 0; i < d->order->len; i++) {
		Item *it = d->order->pdata[i];
		char *f = g_utf8_casefold(item_name(it), -1);
		gboolean yes = g_str_has_prefix(f, want);
		g_free(f);
		if (yes) {
			select_only(d, it);
			break;
		}
	}
	g_free(want);
}

gboolean desk_key(Desktop *d, GdkEventKey *e)
{
	if (d->rename_key)
		return FALSE;
	gboolean cmd = (e->state & CMD_MASK) != 0, shift = (e->state & GDK_SHIFT_MASK) != 0;
	guint k = gdk_keyval_to_lower(e->keyval);
	d->menu_point = FALSE;
	if (cmd) {
		switch (k) {
		case GDK_KEY_o:
		case GDK_KEY_Down:
			open_chosen(d);
			return TRUE;
		case GDK_KEY_BackSpace:
		case GDK_KEY_Delete:
			trash_or_eject(d);
			return TRUE;
		case GDK_KEY_e:
			eject_chosen(d);
			return TRUE;
		case GDK_KEY_i:
			win_action(d->w, "info");
			return TRUE;
		case GDK_KEY_d:
			win_action(d->w, "duplicate");
			return TRUE;
		case GDK_KEY_c:
			win_action(d->w, "copy");
			return TRUE;
		case GDK_KEY_v:
			win_action(d->w, "paste");
			return TRUE;
		case GDK_KEY_a:
			desk_select_all(d);
			return TRUE;
		case GDK_KEY_n:
			win_action(d->w, shift ? "new-folder" : "new-window");
			return TRUE;
		case GDK_KEY_y:
			win_action(d->w, "quickview");
			return TRUE;
		case GDK_KEY_comma:
			prefs_show(GTK_WINDOW(d->win), 0);
			return TRUE;
		case GDK_KEY_j:
			view_options_show(d->w);
			return TRUE;
		}
		return FALSE;
	}
	switch (e->keyval) {
	case GDK_KEY_Return:
	case GDK_KEY_KP_Enter:
		desk_rename(d);
		return TRUE;
	case GDK_KEY_space:
		win_action(d->w, "quickview");
		return TRUE;
	case GDK_KEY_Escape:
		if (d->w->qv)
			quickview_close(d->w);
		else {
			select_none(d);
			selection_changed(d);
		}
		return TRUE;
	case GDK_KEY_Left:
	case GDK_KEY_KP_Left:
		move_cursor(d, -1, 0, shift);
		return TRUE;
	case GDK_KEY_Right:
	case GDK_KEY_KP_Right:
		move_cursor(d, 1, 0, shift);
		return TRUE;
	case GDK_KEY_Up:
	case GDK_KEY_KP_Up:
		move_cursor(d, 0, -1, shift);
		return TRUE;
	case GDK_KEY_Down:
	case GDK_KEY_KP_Down:
		move_cursor(d, 0, 1, shift);
		return TRUE;
	}
	gunichar c = gdk_keyval_to_unicode(e->keyval);
	if (c && g_unichar_isprint(c) && !(e->state & GDK_MOD1_MASK)) {
		type_ahead(d, c, e->time);
		return TRUE;
	}
	return FALSE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Desktop *d)
{
	(void)w;
	return desk_key(d, e);
}

static gboolean on_focus(GtkWidget *w, GdkEventFocus *e, Desktop *d)
{
	(void)w;
	d->focused = e->in;
	for (guint i = 0; i < d->order->len; i++)
		if (item_sel(d, d->order->pdata[i]))
			redraw_item(d, d->order->pdata[i]);
	return FALSE;
}

/* ---- The menus' own: the tags, the empty desktop's View items ---- */

void desk_tags(Desktop *d)
{
	GList *sel = desk_selected(d), *files = NULL;
	Item *first = sel ? item_of_entry(d, sel->data) : NULL;
	for (GList *l = sel; l; l = l->next) {
		Entry *e = l->data;
		if (desk_is_volume(e) || !g_file_peek_path(e->file))
			continue;
		files = g_list_append(files, g_object_ref(e->file));
	}
	if (files && first) {
		gtk_widget_set_size_request(d->anchor, ICON, ICON);
		gtk_fixed_move(GTK_FIXED(d->fixed), d->anchor, (int)icon_x(first), (int)icon_y(first));
		gtk_widget_show(d->anchor);
		tags_popover(d->anchor, d->w, files);
	}
	g_list_free_full(files, g_object_unref);
	g_list_free(sel);
}

gboolean desk_uses_stacks(Desktop *d)
{
	return d->use_stacks;
}

const char *desk_sort_by(Desktop *d)
{
	return sort_keys[d->sort];
}

/* Clean Up: each icon into the nearest free place of the grid. Clean Up By: all of them
 * in that order, from the top right (then free to move again). */
static void clean_up(Desktop *d, int by)
{
	if (d->use_stacks)
		return;
	int rows = grid_rows(d), at = 0;
	guint8 *occ = g_new0(guint8, grid_cols(d) * rows);
	if (by < 0) {
		for (guint i = 0; i < d->order->len; i++) {
			Item *it = d->order->pdata[i];
			int c, r, fc, fr;
			nearest_cell(d, it->x, it->y, &c, &r);
			if (free_cell_near(d, occ, c, r, &fc, &fr)) {
				cell_pos(d, fc, fr, &it->x, &it->y);
				occ[fc * rows + fr] = 1;
			}
			remember(d, it);
		}
	} else {
		GPtrArray *fs = g_ptr_array_new();
		for (guint i = 0; i < d->files->len; i++)
			g_ptr_array_add(fs, d->files->pdata[i]);
		sort_mode = by;
		g_ptr_array_sort(fs, cmp_sort);
		for (guint i = 0; i < d->vols->len + fs->len; i++) {
			Item *it = i < d->vols->len ? d->vols->pdata[i] : fs->pdata[i - d->vols->len];
			next_free(d, occ, &at, &it->x, &it->y);
			remember(d, it);
		}
		g_ptr_array_unref(fs);
	}
	g_free(occ);
	save_places(d);
	arrange(d);
}

static void change_wallpaper(void)
{
	char *s = g_find_program_in_path("g4-settings");
	const char *settings[] = {"g4-settings", "desktop", NULL}, *shell[] = {"g4-shell", "--open", "wallpaper", NULL};
	g_spawn_async(NULL, (char **)(s ? settings : shell), NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
	g_free(s);
}

static GSimpleActionGroup *desk_menu_actions;   /* (the menu bar's, while the desktop is in front) */

void desk_action(Desktop *d, const char *a)
{
	if (!strcmp(a, "new-folder"))
		d->name_new = TRUE;          /* (window.c makes it, then desk_after_op) */
	else if (!strcmp(a, "wallpaper"))
		change_wallpaper();
	else if (!strcmp(a, "stacks")) {
		d->use_stacks = !d->use_stacks;
		GAction *st = desk_menu_actions ? g_action_map_lookup_action(G_ACTION_MAP(desk_menu_actions), "use-stacks") : NULL;
		if (st)   /* (View > Use Stacks's tick) */
			g_simple_action_set_state(G_SIMPLE_ACTION(st), g_variant_new_boolean(d->use_stacks));
		g_hash_table_remove_all(d->open_stacks);
		save_settings(d);
		arrange(d);
	} else if (g_str_has_prefix(a, "sort-")) {
		for (int i = 0; i < N_DS; i++)
			if (!strcmp(a + 5, sort_keys[i]))
				d->sort = i;
		save_settings(d);
		arrange(d);
	} else if (!strcmp(a, "cleanup"))
		clean_up(d, -1);
	else if (g_str_has_prefix(a, "cleanup-")) {
		for (int i = DS_NAME; i < N_DS; i++)
			if (!strcmp(a + 8, sort_keys[i]))
				clean_up(d, i);
	}
}

/* ---- The look (View Options) ---- */

static void look_layout(Desktop *d)
{
	PangoFontDescription *fd = pango_font_description_new();
	pango_font_description_set_family(fd, "Inter");
	pango_font_description_set_weight(fd, PANGO_WEIGHT_SEMIBOLD);
	pango_font_description_set_absolute_size(fd, text_px * PANGO_SCALE);
	pango_layout_set_font_description(d->layout, fd);
	pango_font_description_free(fd);
	pango_layout_set_width(d->layout, LABEL_W * PANGO_SCALE);
	pango_layout_set_alignment(d->layout, label_right ? PANGO_ALIGN_LEFT : PANGO_ALIGN_CENTER);
}

void desk_get_look(Desktop *d, ViewLook *l, int *sort)
{
	(void)d;
	l->icon = icon_px;
	l->spacing = spacing_px;
	l->text_px = text_px;
	l->label_right = label_right;
	l->previews = previews;
	if (sort)
		*sort = d->sort;
}

void desk_set_look(Desktop *d, ViewLook *l)
{
	end_rename(d, TRUE);
	/* Each icon keeps its place in the grid (its column and row) as the grid's size
	 * changes: what was where stays there, nothing piles up on anything else. */
	int n = d->order->len, *cell = g_new(int, 2 * MAX(n, 1));
	for (int i = 0; i < n; i++) {
		Item *it = d->order->pdata[i];
		nearest_cell(d, it->x, it->y, &cell[2 * i], &cell[2 * i + 1]);
	}
	icon_px = CLAMP(l->icon, 16, 128);
	spacing_px = CLAMP(l->spacing, 0, 60);
	text_px = CLAMP(l->text_px, 10, 16);
	label_right = l->label_right;
	previews = l->previews;
	look_layout(d);
	save_settings(d);
	if (!d->use_stacks && d->sort <= DS_GRID) {
		int cols = grid_cols(d), rows = grid_rows(d);
		guint8 *occ = g_new0(guint8, cols * rows);
		for (int i = 0; i < n; i++) {
			Item *it = d->order->pdata[i];
			int c = MIN(cell[2 * i], cols - 1), r = MIN(cell[2 * i + 1], rows - 1), fc, fr;
			if (free_cell_near(d, occ, c, r, &fc, &fr)) {
				occ[fc * rows + fr] = 1;
				cell_pos(d, fc, fr, &it->x, &it->y);
			}
			remember(d, it);
		}
		g_free(occ);
		save_places(d);
	}
	g_free(cell);
	arrange(d);       /* (previews asked for again at the new size) */
}

/* Finder Preferences changed: which disks show, folders on top, extensions. */
void desk_prefs_changed(void)
{
	Desktop *d = desk;
	if (!d)
		return;
	read_settings(d);
	look_layout(d);
	read_vols(d);
	arrange(d);
	gtk_widget_queue_draw(d->area);
}

/* ---- The screen, the wallpaper and the work area ---- */

static void wall_update(Desktop *d)
{
	if (d->wall) {
		cairo_surface_destroy(d->wall);
		d->wall = NULL;
	}
	GdkDisplay *gd = gdk_display_get_default();
	Display *x = GDK_DISPLAY_XDISPLAY(gd);
	Atom type;
	int fmt;
	unsigned long n, after;
	unsigned char *v = NULL;
	gdk_x11_display_error_trap_push(gd);
	if (XGetWindowProperty(x, DefaultRootWindow(x), d->a_rootpmap, 0, 1, False, XA_PIXMAP, &type, &fmt, &n, &after, &v) == Success && v &&
	    n == 1 && type == XA_PIXMAP) {
		Pixmap pm = (Pixmap) * (unsigned long *)v;
		Window rr;
		int xx, yy;
		unsigned int w, h, bw, depth;
		if (XGetGeometry(x, pm, &rr, &xx, &yy, &w, &h, &bw, &depth) && (int)depth == DefaultDepth(x, DefaultScreen(x)))
			d->wall = cairo_xlib_surface_create(x, pm, DefaultVisual(x, DefaultScreen(x)), (int)w, (int)h);
	}
	if (v)
		XFree(v);
	gdk_x11_display_error_trap_pop_ignored(gd);
}

static void read_screen(Desktop *d)
{
	GdkDisplay *gd = gdk_display_get_default();
	Display *x = GDK_DISPLAY_XDISPLAY(gd);
	/* The root window's own size, asked of the server: Xlib's DisplayWidth() lags one
	 * change behind when a game switches the screen's mode and back. */
	Window root_ret;
	int rx, ry;
	unsigned int rw, rh, rb, rd;
	if (XGetGeometry(x, DefaultRootWindow(x), &root_ret, &rx, &ry, &rw, &rh, &rb, &rd)) {
		d->sw = (int)rw;
		d->sh = (int)rh;
	} else {
		d->sw = DisplayWidth(x, DefaultScreen(x));
		d->sh = DisplayHeight(x, DefaultScreen(x));
	}
	GdkMonitor *m = gdk_display_get_primary_monitor(gd);
	if (!m)
		m = gdk_display_get_monitor(gd, 0);
	if (m)
		gdk_monitor_get_workarea(m, &d->work);
	else {
		d->work.x = d->work.y = 0;
		d->work.width = d->sw;
		d->work.height = d->sh;
	}
}

static void fit_window(Desktop *d)
{
	gtk_widget_set_size_request(d->area, d->sw, d->sh);
	gtk_window_move(GTK_WINDOW(d->win), 0, 0);
	gtk_window_resize(GTK_WINDOW(d->win), d->sw, d->sh);
}

static GdkFilterReturn root_filter(GdkXEvent *xev, GdkEvent *ev, gpointer p)
{
	(void)ev;
	Desktop *d = p;
	XEvent *x = xev;
	if (x->type == PropertyNotify) {
		if (x->xproperty.atom == d->a_rootpmap) {
			wall_update(d);
			gtk_widget_queue_draw(d->area);
		} else if (x->xproperty.atom == d->a_workarea) {
			/* Only if it really changed: nothing to re-arrange or redraw otherwise. */
			GdkRectangle was = d->work;
			int sw = d->sw, sh = d->sh;
			read_screen(d);
			if (!gdk_rectangle_equal(&was, &d->work) || sw != d->sw || sh != d->sh)
				arrange(d);
		}
	}
	return GDK_FILTER_CONTINUE;
}

static void on_screen_changed(GdkScreen *s, Desktop *d)
{
	(void)s;
	read_screen(d);
	fit_window(d);
	arrange(d);
}

/* ---- Files' menus in the menu bar while the desktop is in front, as Finder's ---- */

/* Its actions, by the names a window's have (window.c's menus): what a window has that the desktop hasn't
 * (Back, View's modes, tabs) is dimmed while it's in front */
static void da_do(GSimpleAction *a, GVariant *v, gpointer d)
{
	(void)v;
	win_action(((Desktop *)d)->w, g_action_get_name(G_ACTION(a)));
}

static void da_open(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; open_chosen(d); }
static void da_rename(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; desk_rename(d); }
static void da_trash(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; trash_or_eject(d); }
static void da_eject(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; eject_chosen(d); }
static void da_clean_up(GSimpleAction *a, GVariant *v, gpointer d) { (void)a; (void)v; desk_action(d, "cleanup"); }

static void da_stacks(GSimpleAction *a, GVariant *v, gpointer d)
{
	(void)a;
	(void)v;
	desk_action(d, "stacks");
}

/* Go: a new window there, as Finder's does from the desktop */
static void da_go(GSimpleAction *a, GVariant *v, gpointer d)
{
	(void)a;
	GFile *place = files_place(g_variant_get_string(v, NULL));
	if (place) {
		win_new(place, ((Desktop *)d)->w->mode);
		g_object_unref(place);
	}
}

/* Edit: the name being typed under an icon, else the icons */
static void da_edit(GSimpleAction *a, GVariant *v, gpointer data)
{
	(void)v;
	Desktop *d = data;
	const char *n = g_action_get_name(G_ACTION(a));
	GtkWidget *f = gtk_window_get_focus(GTK_WINDOW(d->win));
	if (f && GTK_IS_EDITABLE(f)) {
		if (!strcmp(n, "cut"))
			gtk_editable_cut_clipboard(GTK_EDITABLE(f));
		else if (!strcmp(n, "copy"))
			gtk_editable_copy_clipboard(GTK_EDITABLE(f));
		else if (!strcmp(n, "paste"))
			gtk_editable_paste_clipboard(GTK_EDITABLE(f));
		else
			gtk_editable_select_region(GTK_EDITABLE(f), 0, -1);
	} else if (!strcmp(n, "select-all"))
		desk_select_all(d);
	else if (strcmp(n, "cut"))
		win_action(d->w, n);   /* (copy, paste) */
}

static const GActionEntry desk_actions[] = {
	{"new-window", da_do, NULL, NULL, NULL, {0}}, {"new-folder", da_do, NULL, NULL, NULL, {0}},
	{"open", da_open, NULL, NULL, NULL, {0}}, {"info", da_do, NULL, NULL, NULL, {0}},
	{"rename", da_rename, NULL, NULL, NULL, {0}}, {"duplicate", da_do, NULL, NULL, NULL, {0}},
	{"quickview", da_do, NULL, NULL, NULL, {0}}, {"trash", da_trash, NULL, NULL, NULL, {0}},
	{"eject", da_eject, NULL, NULL, NULL, {0}}, {"tags", da_do, NULL, NULL, NULL, {0}},
	{"preferences", da_do, NULL, NULL, NULL, {0}}, {"empty-trash", da_do, NULL, NULL, NULL, {0}},
	{"view-options", da_do, NULL, NULL, NULL, {0}},
	{"cut", da_edit, NULL, NULL, NULL, {0}}, {"copy", da_edit, NULL, NULL, NULL, {0}},
	{"paste", da_edit, NULL, NULL, NULL, {0}}, {"select-all", da_edit, NULL, NULL, NULL, {0}},
	{"go", da_go, "s", NULL, NULL, {0}}, {"use-stacks", NULL, NULL, "false", da_stacks, {0}},
	{"clean-up", da_clean_up, NULL, NULL, NULL, {0}},
};

/* What GTK says on a GtkApplicationWindow's X window, said here on the desktop's by hand (it is no window of
 * the application's: Hide Files and Quit leave it be): where Files is on the session bus, its menus (the
 * application's own, GtkApplication's exports) and the desktop's actions, exported here. g4-shell reads them
 * when the desktop comes to the front. */
static void desk_menus_export(Desktop *d)
{
	GDBusConnection *c = g_application_get_dbus_connection(G_APPLICATION(app));
	const char *base = g_application_get_dbus_object_path(G_APPLICATION(app));
	GdkWindow *gw = gtk_widget_get_window(d->win);
	if (!c || !base || !gw || !GDK_IS_X11_WINDOW(gw))
		return;
	GSimpleActionGroup *g = g_simple_action_group_new();
	g_action_map_add_action_entries(G_ACTION_MAP(g), desk_actions, G_N_ELEMENTS(desk_actions), d);
	GAction *st = g_action_map_lookup_action(G_ACTION_MAP(g), "use-stacks");
	g_simple_action_set_state(G_SIMPLE_ACTION(st), g_variant_new_boolean(d->use_stacks));
	g_autofree char *path = g_strconcat(base, "/window/desktop", NULL);
	g_autofree char *bar = g_strconcat(base, "/menus/menubar", NULL), *own = g_strconcat(base, "/menus/appmenu", NULL);
	g_autoptr(GError) e = NULL;
	if (!g_dbus_connection_export_action_group(c, path, G_ACTION_GROUP(g), &e)) {
		g_printerr("g4-files: the desktop's menus: %s\n", e->message);
		g_object_unref(g);
		return;
	}
	desk_menu_actions = g;
	gdk_x11_window_set_utf8_property(gw, "_GTK_UNIQUE_BUS_NAME", g_dbus_connection_get_unique_name(c));
	gdk_x11_window_set_utf8_property(gw, "_GTK_APPLICATION_OBJECT_PATH", base);
	gdk_x11_window_set_utf8_property(gw, "_GTK_WINDOW_OBJECT_PATH", path);
	gdk_x11_window_set_utf8_property(gw, "_GTK_APP_MENU_OBJECT_PATH", own);
	gdk_x11_window_set_utf8_property(gw, "_GTK_MENUBAR_OBJECT_PATH", bar);
}

static void on_realize(GtkWidget *w, Desktop *d)
{
	/* The root's picture as this window's background: what X shows of it before (or
	 * without) it being drawn is the wallpaper, not a flash of black. */
	GdkWindow *gw = gtk_widget_get_window(w);
	Display *x = GDK_DISPLAY_XDISPLAY(gdk_window_get_display(gw));
	XSetWindowBackgroundPixmap(x, GDK_WINDOW_XID(gw), ParentRelative);
	publish_icons(d);   /* (arrange() may have run before there was a window) */
	desk_menus_export(d);
}

/* ---- The folder ---- */

static void on_loaded(Loader *l, gpointer p)
{
	(void)l;
	Desktop *d = p;
	read_files(d);
	arrange(d);
	if (d->rename_key && !find_key(d, d->rename_key))
		end_rename(d, FALSE);
}

static void on_row_deleted(GtkTreeModel *m, GtkTreePath *path, Desktop *d)
{
	(void)m;
	(void)path;
	/* (Its Entry is freed next: the Items go now.) */
	read_files(d);
	arrange(d);
}

static void on_row_changed(GtkTreeModel *m, GtkTreePath *path, GtkTreeIter *iter, Desktop *d)
{
	(void)path;
	Entry *e = row_entry(m, iter);
	Item *it = e ? g_hash_table_lookup(d->by_entry, e) : NULL;
	if (it)
		redraw_item(d, it);
	for (guint i = 0; d->stack_items && i < d->stack_items->len; i++) {   /* a stack's top picture */
		Item *s = d->stack_items->pdata[i];
		if (((Item *)s->members->pdata[0])->e == e)
			redraw_item(d, s);
	}
}

/* ---- Starting and stopping ---- */

Win *desk_win(void)
{
	return desk ? desk->w : NULL;
}

void desktop_start(void)
{
	if (desk || !read_settings(NULL))
		return;
	Desktop *d = desk = g_new0(Desktop, 1);
	read_settings(d);
	d->places = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	d->pending = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	d->open_stacks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	d->chosen_stacks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	d->by_entry = g_hash_table_new(NULL, NULL);
	d->order = g_ptr_array_new();
	load_places(d);

	/* ~/Desktop (never home itself, whatever user-dirs.dirs says). */
	const char *dd = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
	char *path = dd && strcmp(dd, g_get_home_dir()) ? g_strdup(dd) : g_build_filename(g_get_home_dir(), "Desktop", NULL);
	g_mkdir_with_parents(path, 0755);
	d->dir = g_file_new_for_path(path);
	g_free(path);

	read_screen(d);
	d->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(d->win), "Desktop");
	gtk_window_set_type_hint(GTK_WINDOW(d->win), GDK_WINDOW_TYPE_HINT_DESKTOP);
	gtk_window_set_decorated(GTK_WINDOW(d->win), FALSE);
	gtk_window_set_skip_taskbar_hint(GTK_WINDOW(d->win), TRUE);
	gtk_window_set_skip_pager_hint(GTK_WINDOW(d->win), TRUE);
	gtk_window_set_keep_below(GTK_WINDOW(d->win), TRUE);
	gtk_window_set_focus_on_map(GTK_WINDOW(d->win), FALSE);
	gtk_widget_set_app_paintable(d->win, TRUE);
	add_class(d->win, "g4-files");
	add_class(d->win, "g4-desktop");
	g_signal_connect(d->win, "realize", G_CALLBACK(on_realize), d);
	g_signal_connect(d->win, "key-press-event", G_CALLBACK(on_key), d);
	g_signal_connect(d->win, "focus-in-event", G_CALLBACK(on_focus), d);
	g_signal_connect(d->win, "focus-out-event", G_CALLBACK(on_focus), d);
	g_signal_connect(d->win, "delete-event", G_CALLBACK(gtk_true), NULL);   /* (it isn't closed) */

	d->fixed = gtk_fixed_new();
	gtk_container_add(GTK_CONTAINER(d->win), d->fixed);
	d->area = gtk_drawing_area_new();
	gtk_widget_set_can_focus(d->area, TRUE);
	/* Motion only with a button down: the pointer passing over wakes nothing. */
	gtk_widget_add_events(d->area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON_MOTION_MASK | GDK_KEY_PRESS_MASK);
	gtk_fixed_put(GTK_FIXED(d->fixed), d->area, 0, 0);
	g_signal_connect(d->area, "draw", G_CALLBACK(on_draw), d);
	g_signal_connect(d->area, "button-press-event", G_CALLBACK(on_press), d);
	g_signal_connect(d->area, "button-release-event", G_CALLBACK(on_release), d);
	g_signal_connect(d->area, "motion-notify-event", G_CALLBACK(on_motion), d);
	g_signal_connect(d->area, "drag-begin", G_CALLBACK(on_drag_begin), d);
	g_signal_connect(d->area, "drag-data-get", G_CALLBACK(on_drag_data_get), d);
	g_signal_connect(d->area, "drag-end", G_CALLBACK(on_drag_end), d);
	g_signal_connect(d->area, "drag-motion", G_CALLBACK(on_drag_motion_own), d);
	g_signal_connect(d->area, "drag-drop", G_CALLBACK(on_drag_drop_own), d);
	g_signal_connect(d->area, "drag-data-received", G_CALLBACK(on_drag_received_own), d);
	drop_setup(d->area, drop_dest, drop_highlight, d);

	d->rename = gtk_entry_new();
	add_class(d->rename, "rename");
	gtk_entry_set_alignment(GTK_ENTRY(d->rename), .5);
	gtk_widget_set_no_show_all(d->rename, TRUE);
	gtk_fixed_put(GTK_FIXED(d->fixed), d->rename, 0, 0);
	g_signal_connect(d->rename, "activate", G_CALLBACK(on_rename_activate), d);
	g_signal_connect(d->rename, "key-press-event", G_CALLBACK(on_rename_key), d);
	g_signal_connect(d->rename, "focus-out-event", G_CALLBACK(on_rename_focus_out), d);
	d->anchor = gtk_label_new(NULL);   /* where the tags' popover points */
	gtk_widget_set_no_show_all(d->anchor, TRUE);
	gtk_fixed_put(GTK_FIXED(d->fixed), d->anchor, 0, 0);

	d->layout = gtk_widget_create_pango_layout(d->area, NULL);
	pango_layout_set_wrap(d->layout, PANGO_WRAP_WORD_CHAR);
	pango_layout_set_ellipsize(d->layout, PANGO_ELLIPSIZE_MIDDLE);
	look_layout(d);

	/* Its Win: Files' menus, Quick View and Get Info act on it as on a window's. */
	d->w = g_new0(Win, 1);
	d->w->desk = d;
	d->w->window = d->win;
	d->w->location = g_object_ref(d->dir);
	d->w->mode = VIEW_ICONS;
	d->w->icon_size = ICON;

	GdkDisplay *gd = gdk_display_get_default();
	Display *x = GDK_DISPLAY_XDISPLAY(gd);
	d->a_rootpmap = XInternAtom(x, "_XROOTPMAP_ID", False);
	d->a_workarea = XInternAtom(x, "_NET_WORKAREA", False);
	GdkWindow *root = gdk_get_default_root_window();
	gdk_window_set_events(root, gdk_window_get_events(root) | GDK_PROPERTY_CHANGE_MASK);
	gdk_window_add_filter(root, root_filter, d);
	wall_update(d);
	GdkScreen *scr = gdk_screen_get_default();
	g_signal_connect(scr, "size-changed", G_CALLBACK(on_screen_changed), d);
	g_signal_connect(scr, "monitors-changed", G_CALLBACK(on_screen_changed), d);

	d->vm = g_volume_monitor_get();
	const char *sigs[] = {"mount-added", "mount-removed", "mount-changed"};
	for (guint i = 0; i < G_N_ELEMENTS(sigs); i++)
		d->vm_sig[i] = g_signal_connect_swapped(d->vm, sigs[i], G_CALLBACK(read_vols_and_arrange), d);
	read_vols(d);

	d->store = store_new(SORT_NAME, GTK_SORT_ASCENDING, GROUP_NONE);
	d->store_sig[0] = g_signal_connect(d->store, "row-deleted", G_CALLBACK(on_row_deleted), d);
	d->store_sig[1] = g_signal_connect(d->store, "row-changed", G_CALLBACK(on_row_changed), d);
	read_files(d);
	d->loader = loader_new(d->dir, d->store, NULL, FALSE, on_loaded, on_loaded, d);

	fit_window(d);
	gtk_widget_show_all(d->win);
	arrange(d);
}

void desktop_stop(void)
{
	Desktop *d = desk;
	if (!d)
		return;
	desk = NULL;
	if (d->w->qv)
		quickview_close(d->w);
	gdk_window_remove_filter(gdk_get_default_root_window(), root_filter, d);
	g_signal_handlers_disconnect_by_data(gdk_screen_get_default(), d);
	for (guint i = 0; i < G_N_ELEMENTS(d->vm_sig); i++)
		if (d->vm_sig[i])
			g_signal_handler_disconnect(d->vm, d->vm_sig[i]);
	g_object_unref(d->vm);
	gtk_widget_destroy(d->win);
	g_signal_handler_disconnect(d->store, d->store_sig[0]);
	g_signal_handler_disconnect(d->store, d->store_sig[1]);
	loader_free(d->loader);
	g_ptr_array_unref(d->order);
	if (d->stack_items)
		g_ptr_array_unref(d->stack_items);
	g_ptr_array_unref(d->files);
	g_ptr_array_unref(d->vols);
	g_object_unref(d->store);
	g_object_unref(d->layout);
	g_hash_table_unref(d->places);
	g_hash_table_unref(d->pending);
	g_hash_table_unref(d->open_stacks);
	g_hash_table_unref(d->chosen_stacks);
	g_hash_table_unref(d->by_entry);
	if (d->band_before)
		g_hash_table_unref(d->band_before);
	if (d->wall)
		cairo_surface_destroy(d->wall);
	g_list_free_full(d->w->select_after, g_object_unref);
	g_object_unref(d->w->location);
	g_free(d->w);
	g_object_unref(d->dir);
	g_free(d->cursor);
	g_free(d->rename_key);
	g_free(d);
}
