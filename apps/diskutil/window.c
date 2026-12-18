/* SPDX-License-Identifier: GPL-2.0-or-later */
/* window.c: Disk Utility's window, laid out as Catalina's: a toolbar of what can be done
 * along the top (Image, First Aid, Partition, Erase, Restore, Burn, Mount, Eject, Info),
 * the disks and their volumes down the left (Internal, External, Disc, Disk Images), and
 * on the right the chosen one: its picture, name and kind, its size in a box, how its
 * space is used in a bar, and the facts about it in a grid.
 *
 * What can't be done to the chosen disk is greyed out, with the reason in its tooltip;
 * the disk G4 Linux is running from says so under its name, with a lock. */
#include "diskutil.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"
#include <string.h>
#include <sys/statvfs.h>

enum { T_IMAGE_NEW, T_IMAGE_OPEN, T_FIRST_AID, T_PARTITION, T_ERASE, T_RESTORE, T_BURN, T_MOUNT, T_EJECT, T_INFO, N_TOOLS };
enum { COL_KEY, COL_MARKUP, COL_ICON, COL_ICON_SEL, COL_EJECT, COL_HEADER, N_COLS };

static GtkWidget *win, *tree, *tool_btn[N_TOOLS], *tool_lbl[N_TOOLS], *mount_glyph;
static GtkTreeStore *store;
static GtkTreeViewColumn *eject_col;
static GtkWidget *details, *empty, *hdr_icon, *hdr_title, *hdr_sub, *hdr_sub2, *cap_label, *cap_caption, *bar, *notice,
	*notice_label, *grid_box, *cell_key[8], *cell_val[8];
static GdkPixbuf *eject_px, *eject_px_sel;
static char *selected_key;
static gboolean busy, filling;

GtkWindow *main_window(void) { return GTK_WINDOW(win); }
void window_busy(gboolean b) { busy = b; }
gboolean window_is_busy(void) { return busy || sheet_open(); }

const Item *window_selected(void) { return model_find(selected_key); }

/* ---- Errors ---- */

void show_error(const char *primary, const char *secondary)
{
	if (sheet_open()) {
		GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(win), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", primary);
		if (secondary)
			gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", secondary);
		gtk_window_set_title(GTK_WINDOW(d), "Disk Utility");
		g_signal_connect(d, "response", G_CALLBACK(gtk_widget_destroy), NULL);
		gtk_widget_show(d);
		return;
	}
	Sheet *s = sheet_new_glyph(GLYPH_INFO, primary, secondary);
	sheet_button(s, "OK", TRUE, NULL, NULL);
	sheet_show(s);
}

/* ---- The details ---- */

static const char *kind_word(const Item *d)
{
	switch (d->media) {
	case MEDIA_INTERNAL:
		return "Internal";
	case MEDIA_OPTICAL:
		/* A disc drive inside the Mac (ATA), or one plugged in */
		return !g_strcmp0(d->connection, "USB") || !g_strcmp0(d->connection, "FireWire") ? "External" : "Internal";
	case MEDIA_IMAGE:
		return "Disk Image";
	default:
		return "External";
	}
}

/* A disk's map, or (with none) the file system across the whole of it */
static const char *disk_layout(const Item *d)
{
	if (!d->table && d->kids->len && ((Item *)d->kids->pdata[0])->whole_fs)
		return fs_name(((Item *)d->kids->pdata[0])->fstype, ((Item *)d->kids->pdata[0])->fsversion);
	return table_name(d->table);
}

static char *subtitle(const Item *it)
{
	const Item *d = item_disk(it);
	const char *conn = d->connection ? d->connection : "";
	if (d->media == MEDIA_IMAGE)
		return it->is_disk ? g_strdup_printf("Disk Image • %s", disk_layout(d))
				   : g_strdup_printf("Disk Image Volume • %s", fs_name(it->fstype, it->fsversion));
	if (d->optical)
		return it->is_disk ? g_strdup_printf("%s %s Disc Drive%s%s", conn, kind_word(d), d->disc ? " • " : "", d->disc ? d->disc : "")
				   : g_strdup_printf("%s Disc • %s", conn, fs_name(it->fstype, it->fsversion));
	if (it->is_disk)
		return g_strdup_printf("%s %s Physical Disk • %s", conn, kind_word(d), disk_layout(d));
	return g_strdup_printf("%s %s Physical Volume • %s", conn, kind_word(d), fs_name(it->fstype, it->fsversion));
}

static char *third_line(const Item *it)
{
	const Item *d = item_disk(it);
	if (it->root)
		return g_strdup(os_name());
	if (it->bootstrap)
		return g_strdup("G4 Linux's bootstrap partition");
	if (it->is_disk && d->system)
		return g_strdup_printf("Startup disk: %s", os_name());
	if (d->media == MEDIA_IMAGE && d->backing)
		return g_strdup(d->backing);
	if (!it->is_disk && it->mount)
		return g_strdup_printf("Mounted at %s", it->mount);
	return g_strdup("");
}

static void usage_now(const Item *it, guint64 *used, guint64 *avail, gboolean *have)
{
	*have = FALSE;
	if (!it->mount)
		return;
	struct statvfs sv;
	if (!statvfs(it->mount, &sv) && sv.f_blocks) {
		*avail = (guint64)sv.f_bavail * sv.f_frsize;
		*used = ((guint64)sv.f_blocks - sv.f_bfree) * sv.f_frsize;
		*have = TRUE;
	}
}

static void set_cell(int i, const char *key, const char *val)
{
	gtk_label_set_text(GTK_LABEL(cell_key[i]), key);
	gtk_label_set_text(GTK_LABEL(cell_val[i]), val ? val : "—");
	gtk_widget_set_tooltip_text(cell_val[i], val && strlen(val) > 24 ? val : NULL);
}

static const char *disk_type(const Item *d)
{
	switch (d->media) {
	case MEDIA_STICK:
		return "USB stick";
	case MEDIA_CARD:
		return "Memory card";
	case MEDIA_OPTICAL:
		return "Disc drive";
	case MEDIA_IMAGE:
		return "Disk image";
	default:
		return d->rotational ? "Hard disk" : "Solid-state disk";
	}
}

static const char *smart_word(const Item *d)
{
	switch (d->smart) {
	case SMART_OK:
		return "Verified";
	case SMART_FAILING:
		return "Failing";
	case SMART_UNSUPPORTED:
		return "Not supported";
	case SMART_UNREAD:
		return "Not read";
	default:
		return "Not supported";
	}
}

static int count_volumes(const Item *d)
{
	int n = 0;
	for (guint i = 0; i < d->kids->len; i++)
		if (!((Item *)d->kids->pdata[i])->hidden)
			n++;
	return n;
}

static void details_update(void)
{
	const Item *it = window_selected();
	gtk_widget_set_visible(details, it != NULL);
	gtk_widget_set_visible(empty, it == NULL);
	if (!it)
		return;
	const Item *d = item_disk(it);
	gtk_label_set_text(GTK_LABEL(hdr_title), it->name);
	g_autofree char *sub = subtitle(it), *third = third_line(it), *cap = fmt_size(it->size);
	gtk_label_set_text(GTK_LABEL(hdr_sub), sub);
	gtk_label_set_text(GTK_LABEL(hdr_sub2), third);
	gtk_widget_set_visible(hdr_sub2, *third != 0);
	gtk_label_set_text(GTK_LABEL(cap_label), d->optical && !d->has_media ? "No disc" : cap);
	guint64 used = 0, avail = 0;
	gboolean have = FALSE;
	usage_now(it, &used, &avail, &have);
	g_autofree char *caption = NULL;
	if (it->is_disk) {
		int n = count_volumes(it);
		caption = d->optical && !d->has_media ? g_strdup("PUT IN A DISC")
						      : g_strdup_printf("%d VOLUME%s", n, n == 1 ? "" : "S");
	} else
		caption = g_strdup(have ? "MOUNTED" : it->fstype && !strcmp(it->fstype, "swap") ? "SWAP" : "NOT MOUNTED");
	gtk_label_set_text(GTK_LABEL(cap_caption), caption);

	/* The notice: locked, or failing */
	const char *note = it->locked ? it->locked : d->locked && it->is_disk ? d->locked : NULL;
	if (d->smart == SMART_FAILING)
		note = "This disk says it is failing (S.M.A.R.T.). Copy what matters on it somewhere else now.";
	gtk_widget_set_visible(notice, note != NULL);
	if (note)
		gtk_label_set_text(GTK_LABEL(notice_label), note);

	/* The grid */
	g_autofree char *size = fmt_size(it->size), *u = have ? fmt_size(used) : NULL, *a = have ? fmt_size(avail) : NULL;
	const char *base = strrchr(it->device, '/');
	base = base ? base + 1 : it->device;
	if (!it->is_disk) {
		set_cell(0, "Mount Point:", it->mount ? it->mount : "Not mounted");
		set_cell(1, "Capacity:", size);
		set_cell(2, "Available:", a);
		set_cell(3, "Used:", u);
		g_autofree char *type = g_strdup_printf("%s %s Volume", d->connection ? d->connection : "", kind_word(d));
		set_cell(4, "Type:", d->media == MEDIA_IMAGE ? "Disk image volume" : type);
		set_cell(5, "File System:", fs_name(it->fstype, it->fsversion));
		set_cell(6, "Connection:", d->connection);
		set_cell(7, "Device:", base);
	} else if (d->optical) {
		set_cell(0, "Location:", kind_word(d));
		set_cell(1, "Disc:", d->disc ? d->disc : d->has_media ? "A disc" : "No disc");
		set_cell(2, "Capacity:", d->has_media ? size : NULL);
		g_autofree char *kids = g_strdup_printf("%d", count_volumes(it));
		set_cell(3, "Child count:", kids);
		g_autofree char *model = d->vendor || d->model ? g_strdup_printf("%s %s", d->vendor ? d->vendor : "", d->model ? d->model : "") : NULL;
		set_cell(4, "Type:", "Disc drive");
		set_cell(5, "Model:", model ? g_strstrip(model) : NULL);
		set_cell(6, "Connection:", d->connection);
		set_cell(7, "Device:", base);
	} else {
		set_cell(0, d->media == MEDIA_IMAGE ? "Image:" : "Location:", d->media == MEDIA_IMAGE ? d->backing : kind_word(d));
		set_cell(1, "Capacity:", size);
		g_autofree char *kids = g_strdup_printf("%d", count_volumes(it));
		set_cell(2, "Child count:", kids);
		set_cell(3, "Partition Map:", table_name(d->table));
		set_cell(4, "Type:", disk_type(d));
		set_cell(5, d->media == MEDIA_IMAGE ? "Read-only:" : "S.M.A.R.T. status:",
			 d->media == MEDIA_IMAGE ? (d->read_only ? "Yes" : "No") : smart_word(d));
		set_cell(6, "Connection:", d->connection);
		set_cell(7, "Device:", base);
	}
	GtkStyleContext *sc = gtk_widget_get_style_context(cell_val[5]);
	if (it->is_disk && d->smart == SMART_FAILING)
		gtk_style_context_add_class(sc, "du-error");
	else
		gtk_style_context_remove_class(sc, "du-error");
	gtk_widget_queue_draw(hdr_icon);
	gtk_widget_queue_draw(bar);
}

static gboolean icon_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	const Item *it = window_selected();
	if (it)
		draw_disk_icon(cr, it, 0, 0, gtk_widget_get_allocated_width(w));
	return FALSE;
}

/* The bar: a volume's used and free space, or a disk's volumes side by side. */
typedef struct {
	guint32 rgb;
	char *name, *value;
	double frac;
	gboolean outline;
} Seg;

static void seg_add(GArray *a, guint32 rgb, const char *name, char *value, double frac, gboolean outline)
{
	Seg s = {rgb, g_strdup(name), value, frac, outline};
	g_array_append_val(a, s);
}

static GArray *segments(const Item *it, gboolean *outlined_track)
{
	GArray *a = g_array_new(FALSE, TRUE, sizeof(Seg));
	*outlined_track = TRUE;
	if (!it->is_disk) {
		guint64 used = 0, avail = 0;
		gboolean have = FALSE;
		usage_now(it, &used, &avail, &have);
		guint64 total = it->size ? it->size : 1;
		if (have) {
			seg_add(a, 0x3d9bf5, "Used", fmt_size(used), (double)used / total, FALSE);
			guint64 other = it->size > used + avail ? it->size - used - avail : 0;
			seg_add(a, 0x9a9aa0, "Reserved", other > it->size / 200 ? fmt_size(other) : g_strdup("--"), (double)other / total, FALSE);
			seg_add(a, 0xffffff, "Free", fmt_size(avail), (double)avail / total, TRUE);
		} else {
			seg_add(a, 0x3d9bf5, "Used", g_strdup("--"), 0, FALSE);
			seg_add(a, 0x9a9aa0, "Reserved", g_strdup("--"), 0, FALSE);
			seg_add(a, 0xffffff, "Free", g_strdup(it->fstype ? "Mount it to see" : "--"), 0, TRUE);
		}
		return a;
	}
	guint64 total = it->size ? it->size : 1, covered = 0;
	for (guint i = 0; i < it->kids->len; i++) {
		const Item *v = it->kids->pdata[i];
		if (v->hidden)
			continue;
		seg_add(a, fs_colour(v), v->name, fmt_size(v->size), (double)v->size / total, FALSE);
		covered += v->size;
	}
	if (it->size > covered && it->size - covered > it->size / 100 && !(it->optical && !it->has_media))
		seg_add(a, 0xffffff, it->kids->len ? "Free space" : "Not partitioned", fmt_size(it->size - covered),
			(double)(it->size - covered) / total, TRUE);
	return a;
}

static void free_segs(GArray *a)
{
	for (guint i = 0; i < a->len; i++) {
		g_free(g_array_index(a, Seg, i).name);
		g_free(g_array_index(a, Seg, i).value);
	}
	g_array_free(a, TRUE);
}

static gboolean bar_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	const Item *it = window_selected();
	if (!it)
		return FALSE;
	double W = gtk_widget_get_allocated_width(w), H = 22, x0 = 2;
	double BW = W - 4;
	gboolean outlined;
	GArray *segs = segments(it, &outlined);
	guint32 base = theme_rgb("g4_content", 0xffffff), edge = theme_rgb("g4_border", 0xb9b9be);   /* (Light or Dark) */
	/* The track */
	rounded(cr, x0 + .5, 1.5, BW - 1, H, 5);
	set_rgb(cr, base, 1);
	cairo_fill_preserve(cr);
	set_rgb(cr, edge, 1);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	cairo_save(cr);
	rounded(cr, x0 + 1, 2, BW - 2, H - 1, 4.5);
	cairo_clip(cr);
	double x = x0 + 1;
	/* Each part, the smallest still to be seen */
	for (guint i = 0; i < segs->len; i++) {
		Seg *s = &g_array_index(segs, Seg, i);
		if (s->outline || s->frac <= 0)
			continue;
		double sw = MAX(3, (BW - 2) * s->frac);
		set_rgb(cr, s->rgb, 1);
		cairo_rectangle(cr, x, 2, sw, H - 1);
		cairo_fill(cr);
		x += sw;
		if (it->is_disk) {
			set_rgb(cr, base, 1);
			cairo_rectangle(cr, x, 2, 1.5, H - 1);
			cairo_fill(cr);
			x += 1.5;
		}
	}
	cairo_restore(cr);
	/* The legend, three to a row as Catalina sets it out */
	double col = BW / 3, y = H + 16;
	for (guint i = 0; i < segs->len; i++) {
		Seg *s = &g_array_index(segs, Seg, i);
		double lx = x0 + (i % 3) * col, ly = y + (i / 3) * 46;
		rounded(cr, lx + .5, ly + 3.5, 11, 11, 3);
		set_rgb(cr, s->outline ? base : s->rgb, 1);
		cairo_fill_preserve(cr);
		set_rgb(cr, s->outline ? edge : s->rgb, 1);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		text_at(w, cr, s->name, lx + 20, ly, 13, 600, theme_rgb("g4_text", 0x1d1d1f), 0, col - 26);
		text_at(w, cr, s->value, lx + 20, ly + 19, 13, 400, theme_rgb("g4_text_secondary", 0x6e6e73), 0, col - 26);
	}
	int rows = (int)(segs->len + 2) / 3;
	int want = (int)(H + 16 + rows * 46 - 6);
	if (gtk_widget_get_allocated_height(w) != want)
		gtk_widget_set_size_request(w, -1, want);
	free_segs(segs);
	return FALSE;
}

/* ---- The toolbar ---- */

/* The menu bar's name for each tool's action (app.*), NULL for New Image (its two items instead) */
static const char *const TOOL_ACTION[N_TOOLS] = {NULL, "open-image", "first-aid", "partition", "erase", "restore",
						 "burn", "mount", "eject", "info"};

static void tool_set(int t, gboolean on, const char *why)
{
	gtk_widget_set_sensitive(tool_btn[t], on);
	GApplication *app = g_application_get_default();   /* (the menus' items: as the buttons) */
	GAction *a = TOOL_ACTION[t] && app ? g_action_map_lookup_action(G_ACTION_MAP(app), TOOL_ACTION[t]) : NULL;
	if (a)
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), on);
	if (tool_lbl[t])
		gtk_widget_set_sensitive(tool_lbl[t], on || (t == T_IMAGE_NEW && gtk_widget_get_sensitive(tool_btn[T_IMAGE_OPEN])));
	if (!on && why)
		gtk_widget_set_tooltip_text(tool_btn[t], why);
	else
		gtk_widget_set_tooltip_text(tool_btn[t], g_object_get_data(G_OBJECT(tool_btn[t]), "tip"));
}

static gboolean mountable_kids(const Item *d, gboolean *any_mounted, gboolean *any_unmounted)
{
	*any_mounted = *any_unmounted = FALSE;
	for (guint i = 0; i < d->kids->len; i++) {
		const Item *v = d->kids->pdata[i];
		if (!item_mountable(v) || v->locked)
			continue;
		if (v->mount)
			*any_mounted = TRUE;
		else
			*any_unmounted = TRUE;
	}
	return *any_mounted || *any_unmounted;
}

static void update_tools(void)
{
	const Item *it = window_selected();
	const char *why = NULL;
	tool_set(T_IMAGE_NEW, TRUE, NULL);
	tool_set(T_IMAGE_OPEN, TRUE, NULL);
	tool_set(T_INFO, it != NULL, "Choose a disk or volume first.");
	if (!it) {
		for (int t = T_FIRST_AID; t <= T_EJECT; t++)
			tool_set(t, FALSE, "Choose a disk or volume first.");
		tool_set(T_BURN, burn_drive(NULL) != NULL, "There's no disc drive that can burn.");
		return;
	}
	gboolean ok = first_aid_possible(it, &why);
	tool_set(T_FIRST_AID, ok, why);
	ok = partition_possible(it, &why);
	tool_set(T_PARTITION, ok, why);
	ok = erase_possible(it, &why);
	tool_set(T_ERASE, ok, why);
	ok = restore_possible(it, &why);
	tool_set(T_RESTORE, ok, why);
	tool_set(T_BURN, burn_drive(it) != NULL, "There's no disc drive that can burn.");
	/* Mount or Unmount, as the chosen thing is */
	gboolean mounted = FALSE, unmounted = FALSE, can = FALSE;
	if (it->is_disk)
		can = mountable_kids(it, &mounted, &unmounted);
	else if (item_mountable(it) && !it->locked) {
		can = TRUE;
		mounted = it->mount != NULL;
		unmounted = !mounted;
	}
	gboolean unmount = mounted && !unmounted ? TRUE : mounted && it->is_disk;
	gtk_label_set_text(GTK_LABEL(tool_lbl[T_MOUNT]), unmount ? "Unmount" : "Mount");
	GMenu *part = g4_menu_part(GTK_APPLICATION(g_application_get_default()), "mount");   /* (Edit's, as the button) */
	if (part) {
		g_menu_remove_all(part);
		g_menu_append(part, unmount ? "Unmount" : "Mount", "app.mount");
	}
	glyph_set(mount_glyph, unmount ? GLYPH_UNMOUNT : GLYPH_MOUNT);
	g_object_set_data(G_OBJECT(tool_btn[T_MOUNT]), "tip", unmount ? "Unmount" : "Mount");
	tool_set(T_MOUNT, can, it->locked ? it->locked : it->is_disk ? "Nothing on this disk can be mounted." : "This volume can't be mounted.");
	const Item *d = item_disk(it);
	gboolean ej = !d->system && (d->ejectable || d->can_poweroff || d->loop || d->removable) && d->media != MEDIA_INTERNAL &&
		      !(d->optical && !d->has_media) && !(d->test && d->optical);
	tool_set(T_EJECT, ej, d->system ? d->locked : d->media == MEDIA_INTERNAL ? "This disk is inside the Mac: it can't be ejected." : "There's nothing to eject.");
}

/* ---- The sidebar ---- */

static void cell_icon(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *i, gpointer u)
{
	(void)c;
	(void)u;
	GdkPixbuf *p = NULL, *ps = NULL;
	gtk_tree_model_get(m, i, COL_ICON, &p, COL_ICON_SEL, &ps, -1);
	/* (white on the accent, while the list has the keys; else the grey band, and the glyphs as they are) */
	gboolean sel = gtk_widget_has_focus(tree) && gtk_tree_selection_iter_is_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(tree)), i);
	g_object_set(r, "pixbuf", sel ? ps : p, NULL);
	g_clear_object(&p);
	g_clear_object(&ps);
}

static void cell_eject(GtkTreeViewColumn *c, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *i, gpointer u)
{
	(void)c;
	(void)u;
	gboolean show;
	gtk_tree_model_get(m, i, COL_EJECT, &show, -1);
	/* (white on the accent, while the list has the keys; else the grey band, and the glyphs as they are) */
	gboolean sel = gtk_widget_has_focus(tree) && gtk_tree_selection_iter_is_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(tree)), i);
	g_object_set(r, "pixbuf", show ? (sel ? eject_px_sel : eject_px) : NULL, NULL);
}

static gboolean can_select(GtkTreeSelection *s, GtkTreeModel *m, GtkTreePath *p, gboolean cur, gpointer u)
{
	(void)s;
	(void)cur;
	(void)u;
	GtkTreeIter i;
	gboolean header = FALSE;
	if (gtk_tree_model_get_iter(m, &i, p))
		gtk_tree_model_get(m, &i, COL_HEADER, &header, -1);
	return !header;
}

static GdkPixbuf *eject_pixbuf(guint32 c)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 28, 28);
	cairo_t *cr = cairo_create(s);
	draw_glyph(cr, GLYPH_EJECT, 4, 4, 20, c);
	cairo_destroy(cr);
	GdkPixbuf *big = gdk_pixbuf_get_from_surface(s, 0, 0, 28, 28);
	cairo_surface_destroy(s);
	GdkPixbuf *p = gdk_pixbuf_scale_simple(big, 14, 14, GDK_INTERP_BILINEAR);
	g_object_unref(big);
	return p;
}

static gboolean can_eject_row(const Item *d)
{
	return d->is_disk && !d->system && d->media != MEDIA_INTERNAL && (d->has_media || d->loop) &&
	       (d->ejectable || d->can_poweroff || d->loop || d->removable);
}

static gboolean find_key(GtkTreeModel *m, GtkTreeIter *parent, const char *key, GtkTreeIter *out)
{
	GtkTreeIter i;
	if (!gtk_tree_model_iter_children(m, &i, parent))
		return FALSE;
	do {
		g_autofree char *k = NULL;
		gtk_tree_model_get(m, &i, COL_KEY, &k, -1);
		if (k && !g_strcmp0(k, key)) {
			*out = i;
			return TRUE;
		}
		if (find_key(m, &i, key, out))
			return TRUE;
	} while (gtk_tree_model_iter_next(m, &i));
	return FALSE;
}

static void select_key(const char *key)
{
	GtkTreeIter i;
	GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree));
	if (key && find_key(GTK_TREE_MODEL(store), NULL, key, &i)) {
		gtk_tree_selection_select_iter(sel, &i);
		GtkTreePath *p = gtk_tree_model_get_path(GTK_TREE_MODEL(store), &i);
		gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(tree), p, NULL, FALSE, 0, 0);
		gtk_tree_path_free(p);
	} else
		gtk_tree_selection_unselect_all(sel);
}

static void sidebar_fill(void);

/* Light or Dark, or another accent: the sidebar's drawn icons again, and everything drawn redrawn */
void window_theme_changed(void)
{
	if (!tree)
		return;
	g_clear_object(&eject_px);
	eject_px = eject_pixbuf(theme_rgb("g4_text_secondary", 0x6e6e73));
	sidebar_fill();
	for (GList *l = gtk_window_list_toplevels(); l; l = g_list_delete_link(l, l))
		gtk_widget_queue_draw(l->data);
}

static void sidebar_fill(void)
{
	filling = TRUE;
	gtk_tree_store_clear(store);
	static const char *const sections[] = {"Internal", "External", "Disc", "Disk Images"};
	GPtrArray *disks = model_disks();
	int last = -1;
	char *first = NULL;
	for (guint n = 0; disks && n < disks->len; n++) {
		Item *d = disks->pdata[n];
		GtkTreeIter hi, di, vi;
		if ((int)d->section != last) {
			last = d->section;
			g_autofree char *m = g_strdup_printf("<span size='small' weight='600' foreground='#86868b'>%s</span>", sections[d->section]);
			gtk_tree_store_append(store, &hi, NULL);
			gtk_tree_store_set(store, &hi, COL_MARKUP, m, COL_HEADER, TRUE, -1);
		}
		GdkPixbuf *ic = sidebar_icon(d, 18, FALSE), *ics = sidebar_icon(d, 18, TRUE);
		g_autofree char *esc = g_markup_escape_text(d->name, -1);
		g_autofree char *key = item_key(d);
		gtk_tree_store_append(store, &di, NULL);
		gtk_tree_store_set(store, &di, COL_KEY, key, COL_MARKUP, esc, COL_ICON, ic, COL_ICON_SEL, ics, COL_EJECT,
				   can_eject_row(d), COL_HEADER, FALSE, -1);
		g_object_unref(ic);
		g_object_unref(ics);
		if (!first)
			first = g_strdup(key);
		for (guint k = 0; k < d->kids->len; k++) {
			Item *v = d->kids->pdata[k];
			if (v->hidden)
				continue;
			GdkPixbuf *vic = sidebar_icon(v, 18, FALSE), *vics = sidebar_icon(v, 18, TRUE);
			g_autofree char *ve = g_markup_escape_text(v->name, -1);
			g_autofree char *vk = item_key(v);
			gtk_tree_store_append(store, &vi, &di);
			gtk_tree_store_set(store, &vi, COL_KEY, vk, COL_MARKUP, ve, COL_ICON, vic, COL_ICON_SEL, vics, COL_EJECT, FALSE,
					   COL_HEADER, FALSE, -1);
			g_object_unref(vic);
			g_object_unref(vics);
		}
	}
	gtk_tree_view_expand_all(GTK_TREE_VIEW(tree));
	/* The same one as before, if it's still there; else its disk; else the first. */
	const char *want = selected_key;
	g_autofree char *disk_key = NULL;
	if (want && !model_find(want) && strchr(want, '/')) {
		/* /dev/sdb1 gone (erased): its disk, /dev/sdb */
		disk_key = g_strdup(want);
		size_t l = strlen(disk_key);
		while (l && g_ascii_isdigit(disk_key[l - 1]))
			disk_key[--l] = 0;
		if (l && disk_key[l - 1] == 'p' && (g_str_has_prefix(disk_key, "/dev/mmcblk") || g_str_has_prefix(disk_key, "/dev/loop")))
			disk_key[--l] = 0;
		want = model_find(disk_key) ? disk_key : NULL;
	}
	if (!want)
		want = first;
	g_autofree char *keep = g_strdup(want);
	filling = FALSE;
	select_key(keep);
	g_free(first);
}

static void on_selection(GtkTreeSelection *sel, gpointer u)
{
	(void)u;
	if (filling)
		return;
	GtkTreeModel *m;
	GtkTreeIter i;
	g_free(selected_key);
	selected_key = NULL;
	if (gtk_tree_selection_get_selected(sel, &m, &i))
		gtk_tree_model_get(m, &i, COL_KEY, &selected_key, -1);
	details_update();
	update_tools();
}

void window_select(const char *key)
{
	g_free(selected_key);
	selected_key = g_strdup(key);
	/* Not in the sidebar yet (udisks hasn't said)? It's chosen when it comes. */
	GtkTreeIter i;
	if (find_key(GTK_TREE_MODEL(store), NULL, key, &i))
		select_key(key);
	details_update();
	update_tools();
}

static void on_model_changed(gpointer u)
{
	(void)u;
	if (!win)
		return;
	g_autofree char *keep = g_strdup(selected_key);
	g_free(selected_key);
	selected_key = g_strdup(keep);
	sidebar_fill();
	details_update();
	update_tools();
}

/* ---- What the tools do ---- */

static void on_eject_done(gboolean ok, const char *error, gpointer u)
{
	g_autofree char *name = u;
	if (!ok && error) {
		g_autofree char *t = g_strdup_printf("“%s” couldn't be ejected.", name);
		show_error(t, error);
	}
	model_refresh();
}

static void do_eject(const Item *it)
{
	eject_item(it, on_eject_done, g_strdup(item_disk(it)->name));
}

typedef struct {
	GPtrArray *keys;
	guint next;
	char *name;
} MountAll;

static void mount_all_next(MountAll *m);

static void on_mount_done(gboolean ok, const char *error, gpointer u)
{
	MountAll *m = u;
	if (!ok && error) {
		g_autofree char *t = g_strdup_printf("“%s” couldn't be mounted.", m->name);
		show_error(t, error);
		m->next = m->keys->len;
	}
	mount_all_next(m);
}

static void mount_all_next(MountAll *m)
{
	if (m->next < m->keys->len) {
		mount_volume(m->keys->pdata[m->next++], on_mount_done, m);
		return;
	}
	g_ptr_array_free(m->keys, TRUE);
	g_free(m->name);
	g_free(m);
	model_refresh();
}

static void on_unmount_done(gboolean ok, const char *error, gpointer u)
{
	g_autofree char *name = u;
	if (!ok && error) {
		g_autofree char *t = g_strdup_printf("“%s” couldn't be unmounted.", name);
		show_error(t, error);
	}
	model_refresh();
}

static void do_mount(const Item *it)
{
	gboolean mounted = FALSE, unmounted = FALSE;
	if (it->is_disk)
		mountable_kids(it, &mounted, &unmounted);
	else {
		mounted = it->mount != NULL;
		unmounted = !mounted;
	}
	if (mounted) {
		unmount_all(it, on_unmount_done, g_strdup(it->name));
		return;
	}
	MountAll *m = g_new0(MountAll, 1);
	m->keys = g_ptr_array_new_with_free_func(g_free);
	m->name = g_strdup(it->name);
	if (it->is_disk) {
		for (guint i = 0; i < it->kids->len; i++) {
			Item *v = it->kids->pdata[i];
			if (item_mountable(v) && !v->mount && !v->locked)
				g_ptr_array_add(m->keys, item_key(v));
		}
	} else
		g_ptr_array_add(m->keys, item_key(it));
	mount_all_next(m);
}

static void on_image_from_item(GtkMenuItem *mi, gpointer key)
{
	(void)mi;
	const Item *it = model_find(key);
	if (it)
		new_image_start(it, FALSE);
}

static void on_image_from_folder(GtkMenuItem *mi, gpointer u)
{
	(void)mi;
	(void)u;
	new_image_start(NULL, TRUE);
}

static void on_tool(GtkButton *b, gpointer u)
{
	(void)b;
	int t = GPOINTER_TO_INT(u);
	if (window_is_busy())
		return;
	const Item *it = window_selected();
	switch (t) {
	case T_IMAGE_NEW: {
		/* From the chosen disk or volume, or from a folder */
		GtkWidget *menu = gtk_menu_new();
		g_autofree char *from = it ? g_strdup_printf("Image from %s…", it->name) : NULL;
		GtkWidget *a = gtk_menu_item_new_with_label(from ? from : "Image from a Disk…");
		gtk_widget_set_sensitive(a, it && !(item_disk(it)->optical && !item_disk(it)->has_media) &&
						    !(item_disk(it)->test && item_disk(it)->optical));
		GtkWidget *f = gtk_menu_item_new_with_label("Image from a Folder…");
		if (it)
			g_signal_connect_data(a, "activate", G_CALLBACK(on_image_from_item), item_key(it),
					      (GClosureNotify)(void (*)(void))g_free, 0);
		g_signal_connect(f, "activate", G_CALLBACK(on_image_from_folder), NULL);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), a);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), f);
		gtk_widget_show_all(menu);
		gtk_menu_attach_to_widget(GTK_MENU(menu), tool_btn[T_IMAGE_NEW], NULL);
		gtk_menu_popup_at_widget(GTK_MENU(menu), tool_btn[T_IMAGE_NEW], GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
		break;
	}
	case T_IMAGE_OPEN:
		open_image_start();
		break;
	case T_FIRST_AID:
		first_aid_start(it);
		break;
	case T_PARTITION:
		partition_start(it);
		break;
	case T_ERASE:
		erase_start(it);
		break;
	case T_RESTORE:
		restore_start(it);
		break;
	case T_BURN:
		burn_start(it);
		break;
	case T_MOUNT:
		do_mount(it);
		break;
	case T_EJECT:
		do_eject(it);
		break;
	case T_INFO:
		info_start(it);
		break;
	}
}

static gboolean on_tree_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 1 || window_is_busy())
		return FALSE;
	GtkTreePath *p = NULL;
	GtkTreeViewColumn *c = NULL;
	if (!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), (int)e->x, (int)e->y, &p, &c, NULL, NULL))
		return FALSE;
	gboolean handled = FALSE;
	GtkTreeIter i;
	if (c == eject_col && gtk_tree_model_get_iter(GTK_TREE_MODEL(store), &i, p)) {
		gboolean ej;
		g_autofree char *key = NULL;
		gtk_tree_model_get(GTK_TREE_MODEL(store), &i, COL_EJECT, &ej, COL_KEY, &key, -1);
		const Item *it = model_find(key);
		if (ej && it) {
			do_eject(it);
			handled = TRUE;
		}
	}
	gtk_tree_path_free(p);
	return handled;
}

static void on_row_activated(GtkTreeView *tv, GtkTreePath *p, GtkTreeViewColumn *c, gpointer u)
{
	(void)tv;
	(void)c;
	(void)u;
	GtkTreeIter i;
	if (!gtk_tree_model_get_iter(GTK_TREE_MODEL(store), &i, p))
		return;
	g_autofree char *key = NULL;
	gtk_tree_model_get(GTK_TREE_MODEL(store), &i, COL_KEY, &key, -1);
	const Item *it = model_find(key);
	if (it && !it->is_disk && item_mountable(it) && !it->mount && !it->locked && !window_is_busy())
		do_mount(it);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w;
	(void)u;
	guint mods = e->state & (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK);
	if (!mods || window_is_busy())
		return FALSE;
	const Item *it = window_selected();
	switch (gdk_keyval_to_lower(e->keyval)) {
	case GDK_KEY_e:
		if (it && gtk_widget_get_sensitive(tool_btn[T_EJECT]))
			do_eject(it);
		return TRUE;
	case GDK_KEY_i:
		if (it)
			info_start(it);
		return TRUE;
	case GDK_KEY_w:
	case GDK_KEY_q:
		gtk_widget_destroy(win);
		return TRUE;
	}
	return FALSE;
}

/* Every 5 s, the selected volume's used and free space, as they change: the details laid
 * out and drawn again only when what they show would be different. (Each time, it was
 * every label set, a style class changed and the icon and bar redrawn: 1.1% of a G4's
 * processor with Disk Utility open and nothing happening.) */
static gboolean usage_tick(gpointer u)
{
	(void)u;
	static char *shown;
	const Item *it = window_selected();
	if (!it || window_is_busy() || !(it->mount || it->is_disk))
		return G_SOURCE_CONTINUE;
	guint64 used = 0, avail = 0;
	gboolean have = FALSE;
	usage_now(it, &used, &avail, &have);
	g_autofree char *us = have ? fmt_size(used) : NULL, *av = have ? fmt_size(avail) : NULL;
	g_autofree char *now = g_strdup_printf("%p %s %s", (const void *)it, us ? us : "-", av ? av : "-");
	if (g_strcmp0(now, shown)) {
		g_free(shown);
		shown = g_steal_pointer(&now);
		details_update();
	}
	return G_SOURCE_CONTINUE;
}

/* ---- Building it ---- */

static GtkWidget *label(const char *text, const char *cls, float x)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), x);
	if (cls)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), cls);
	return l;
}

static GtkWidget *tool_button(int t, Glyph g, const char *tip, GtkWidget **glyph_out)
{
	GtkWidget *b = gtk_button_new();
	GtkWidget *gl = glyph_new(g, 20);
	gtk_container_add(GTK_CONTAINER(b), gl);
	if (glyph_out)
		*glyph_out = gl;
	gtk_widget_set_focus_on_click(b, FALSE);
	g_object_set_data(G_OBJECT(b), "tip", (gpointer)tip);
	gtk_widget_set_tooltip_text(b, tip);
	g_signal_connect(b, "clicked", G_CALLBACK(on_tool), GINT_TO_POINTER(t));
	tool_btn[t] = b;
	return b;
}

static GtkWidget *tool(int t, Glyph g, const char *name, const char *tip, GtkWidget **glyph_out)
{
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	GtkWidget *b = tool_button(t, g, tip, glyph_out);
	gtk_widget_set_halign(b, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(v), b, FALSE, FALSE, 0);
	tool_lbl[t] = label(name, "du-tool-label", .5);
	gtk_box_pack_start(GTK_BOX(v), tool_lbl[t], FALSE, FALSE, 0);
	return v;
}

static GtkWidget *build_toolbar(void)
{
	GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(tb), "du-toolbar");
	gtk_style_context_add_class(gtk_widget_get_style_context(tb), "g4-toolbar");
	/* Image: new and open, side by side under one name, as Catalina's Volume + and - */
	GtkWidget *iv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	GtkWidget *pair = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(pair), "linked");
	gtk_box_pack_start(GTK_BOX(pair), tool_button(T_IMAGE_NEW, GLYPH_NEW_IMAGE, "New Image…", NULL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pair), tool_button(T_IMAGE_OPEN, GLYPH_OPEN_IMAGE, "Open Image…", NULL), FALSE, FALSE, 0);
	gtk_widget_set_halign(pair, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(iv), pair, FALSE, FALSE, 0);
	tool_lbl[T_IMAGE_NEW] = label("Image", "du-tool-label", .5);
	gtk_box_pack_start(GTK_BOX(iv), tool_lbl[T_IMAGE_NEW], FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), iv, FALSE, FALSE, 0);

	GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_box_pack_start(GTK_BOX(mid), tool(T_FIRST_AID, GLYPH_FIRST_AID, "First Aid", "First Aid: check a volume, and repair it", NULL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), tool(T_PARTITION, GLYPH_PARTITION, "Partition", "Divide a disk into volumes", NULL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), tool(T_ERASE, GLYPH_ERASE, "Erase", "Erase a disk or volume", NULL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), tool(T_RESTORE, GLYPH_RESTORE, "Restore", "Write a disk image to a USB stick or card", NULL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), tool(T_BURN, GLYPH_BURN, "Burn", "Burn a disc image to a CD or DVD", NULL), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), tool(T_MOUNT, GLYPH_UNMOUNT, "Unmount", "Unmount", &mount_glyph), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), tool(T_EJECT, GLYPH_EJECT, "Eject", "Eject (Cmd-E)", NULL), FALSE, FALSE, 0);
	gtk_box_set_center_widget(GTK_BOX(tb), mid);
	gtk_box_pack_end(GTK_BOX(tb), tool(T_INFO, GLYPH_INFO, "Info", "Info (Cmd-I)", NULL), FALSE, FALSE, 0);
	return tb;
}

static GtkWidget *build_sidebar(void)
{
	store = gtk_tree_store_new(N_COLS, G_TYPE_STRING, G_TYPE_STRING, GDK_TYPE_PIXBUF, GDK_TYPE_PIXBUF, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
	tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
	gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(tree), FALSE);
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(tree), FALSE);
	gtk_tree_view_set_show_expanders(GTK_TREE_VIEW(tree), TRUE);
	gtk_tree_view_set_level_indentation(GTK_TREE_VIEW(tree), 6);
	gtk_tree_view_set_activate_on_single_click(GTK_TREE_VIEW(tree), FALSE);
	GtkTreeViewColumn *c = gtk_tree_view_column_new();
	gtk_tree_view_column_set_expand(c, TRUE);
	GtkCellRenderer *ri = gtk_cell_renderer_pixbuf_new();
	g_object_set(ri, "xpad", 3, "ypad", 3, NULL);
	gtk_tree_view_column_pack_start(c, ri, FALSE);
	gtk_tree_view_column_set_cell_data_func(c, ri, cell_icon, NULL, NULL);
	GtkCellRenderer *rt = gtk_cell_renderer_text_new();
	g_object_set(rt, "ellipsize", PANGO_ELLIPSIZE_END, "xpad", 3, NULL);
	gtk_tree_view_column_pack_start(c, rt, TRUE);
	gtk_tree_view_column_add_attribute(c, rt, "markup", COL_MARKUP);
	gtk_tree_view_append_column(GTK_TREE_VIEW(tree), c);
	gtk_tree_view_set_expander_column(GTK_TREE_VIEW(tree), c);
	eject_col = gtk_tree_view_column_new();
	GtkCellRenderer *re = gtk_cell_renderer_pixbuf_new();
	g_object_set(re, "xpad", 8, NULL);
	gtk_tree_view_column_pack_start(eject_col, re, FALSE);
	gtk_tree_view_column_set_cell_data_func(eject_col, re, cell_eject, NULL, NULL);
	gtk_tree_view_append_column(GTK_TREE_VIEW(tree), eject_col);
	GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree));
	gtk_tree_selection_set_mode(sel, GTK_SELECTION_BROWSE);
	gtk_tree_selection_set_select_function(sel, can_select, NULL, NULL);
	g_signal_connect(sel, "changed", G_CALLBACK(on_selection), NULL);
	g_signal_connect(tree, "button-press-event", G_CALLBACK(on_tree_press), NULL);
	g_signal_connect(tree, "row-activated", G_CALLBACK(on_row_activated), NULL);
	eject_px = eject_pixbuf(theme_rgb("g4_text_secondary", 0x6e6e73));
	eject_px_sel = eject_pixbuf(0xffffff);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_style_context_add_class(gtk_widget_get_style_context(sw), "du-sidebar");
	gtk_style_context_add_class(gtk_widget_get_style_context(sw), "g4-sidebar");
	gtk_widget_set_size_request(sw, 236, -1);
	gtk_container_add(GTK_CONTAINER(sw), tree);
	return sw;
}

static GtkWidget *build_details(void)
{
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_style_context_add_class(gtk_widget_get_style_context(sw), "du-pane");
	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(sw), outer);
	empty = label("Choose a disk or volume on the left.", "du-empty", .5);
	gtk_widget_set_vexpand(empty, TRUE);
	gtk_box_pack_start(GTK_BOX(outer), empty, TRUE, TRUE, 0);

	details = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(details), "du-details");
	gtk_box_pack_start(GTK_BOX(outer), details, FALSE, FALSE, 0);
	/* Its picture, name and kind; its size in a box */
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
	hdr_icon = gtk_drawing_area_new();
	gtk_widget_set_size_request(hdr_icon, 76, 76);
	g_signal_connect(hdr_icon, "draw", G_CALLBACK(icon_draw), NULL);
	gtk_widget_set_valign(hdr_icon, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(head), hdr_icon, FALSE, FALSE, 0);
	GtkWidget *names = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	hdr_title = label("", "du-title", 0);
	gtk_label_set_ellipsize(GTK_LABEL(hdr_title), PANGO_ELLIPSIZE_END);
	hdr_sub = label("", "du-sub", 0);
	gtk_label_set_ellipsize(GTK_LABEL(hdr_sub), PANGO_ELLIPSIZE_END);
	hdr_sub2 = label("", "du-sub2", 0);
	gtk_label_set_ellipsize(GTK_LABEL(hdr_sub2), PANGO_ELLIPSIZE_MIDDLE);
	gtk_box_pack_start(GTK_BOX(names), hdr_title, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(names), hdr_sub, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(names), hdr_sub2, FALSE, FALSE, 0);
	gtk_widget_set_valign(names, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(head), names, TRUE, TRUE, 0);
	GtkWidget *capv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	GtkWidget *capbox = gtk_event_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(capbox), "du-capbox");
	cap_label = label("", "du-cap", .5);
	gtk_container_add(GTK_CONTAINER(capbox), cap_label);
	cap_caption = label("", "du-capcap", .5);
	gtk_box_pack_start(GTK_BOX(capv), capbox, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(capv), cap_caption, FALSE, FALSE, 0);
	gtk_widget_set_valign(capv, GTK_ALIGN_CENTER);
	gtk_box_pack_end(GTK_BOX(head), capv, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(details), head, FALSE, FALSE, 0);

	GtkWidget *s1 = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_style_context_add_class(gtk_widget_get_style_context(s1), "du-sep");
	gtk_box_pack_start(GTK_BOX(details), s1, FALSE, FALSE, 0);

	/* What's locked, and why */
	notice = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	gtk_style_context_add_class(gtk_widget_get_style_context(notice), "du-notice");
	GtkWidget *lock = glyph_new(GLYPH_LOCK, 16);
	gtk_widget_set_valign(lock, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(notice), lock, FALSE, FALSE, 0);
	notice_label = label("", NULL, 0);
	gtk_label_set_line_wrap(GTK_LABEL(notice_label), TRUE);
	gtk_box_pack_start(GTK_BOX(notice), notice_label, TRUE, TRUE, 0);
	gtk_widget_show_all(notice);
	gtk_widget_set_no_show_all(notice, TRUE);
	gtk_box_pack_start(GTK_BOX(details), notice, FALSE, FALSE, 0);

	bar = gtk_drawing_area_new();
	gtk_widget_set_size_request(bar, -1, 84);
	gtk_widget_set_margin_top(bar, 22);
	gtk_widget_set_margin_bottom(bar, 18);
	g_signal_connect(bar, "draw", G_CALLBACK(bar_draw), NULL);
	gtk_box_pack_start(GTK_BOX(details), bar, FALSE, FALSE, 0);

	GtkWidget *s2 = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_style_context_add_class(gtk_widget_get_style_context(s2), "du-sep");
	gtk_box_pack_start(GTK_BOX(details), s2, FALSE, FALSE, 0);

	/* The facts, two columns of four */
	grid_box = gtk_event_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(grid_box), "du-info");
	GtkWidget *g = gtk_grid_new();
	gtk_container_add(GTK_CONTAINER(grid_box), g);
	for (int i = 0; i < 8; i++) {
		int col = i < 4 ? 0 : 3, row = i % 4;
		cell_key[i] = label("", "du-key", 0);
		cell_val[i] = label("", "du-val", 1);
		gtk_label_set_ellipsize(GTK_LABEL(cell_val[i]), PANGO_ELLIPSIZE_MIDDLE);
		gtk_widget_set_hexpand(cell_val[i], TRUE);
		const char *edge = row < 3 ? "du-cell" : "du-cell-last";
		gtk_style_context_add_class(gtk_widget_get_style_context(cell_key[i]), edge);
		gtk_style_context_add_class(gtk_widget_get_style_context(cell_val[i]), edge);
		gtk_grid_attach(GTK_GRID(g), cell_key[i], col, row, 1, 1);
		gtk_grid_attach(GTK_GRID(g), cell_val[i], col + 1, row, 1, 1);
	}
	GtkWidget *vs = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
	gtk_style_context_add_class(gtk_widget_get_style_context(vs), "du-vsep");
	gtk_grid_attach(GTK_GRID(g), vs, 2, 0, 1, 4);
	gtk_grid_set_column_homogeneous(GTK_GRID(g), FALSE);
	gtk_widget_set_margin_top(grid_box, 22);
	gtk_box_pack_start(GTK_BOX(details), grid_box, FALSE, FALSE, 0);
	return sw;
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w;
	(void)u;
	win = NULL;
}

/* ---- The menu bar's menus (g4menu.h): each item an action of Disk Utility's, as the toolbar's buttons ---- */

static void a_tool(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)v;
	(void)u;
	for (int t = 0; t < N_TOOLS; t++)
		if (TOOL_ACTION[t] && !strcmp(TOOL_ACTION[t], g_action_get_name(G_ACTION(a))) && gtk_widget_get_sensitive(tool_btn[t]))
			on_tool(NULL, GINT_TO_POINTER(t));
}

static void a_image_from_disk(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a; (void)v; (void)u;
	const Item *it = window_selected();
	if (it && !window_is_busy())
		new_image_start(it, FALSE);
}

static void a_image_from_folder(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a; (void)v; (void)u;
	if (!window_is_busy())
		new_image_start(NULL, TRUE);
}

static void a_close(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; if (win) gtk_widget_destroy(win); }

static const GActionEntry actions[] = {
	{"image-from-disk", a_image_from_disk, NULL, NULL, NULL, {0}},
	{"image-from-folder", a_image_from_folder, NULL, NULL, NULL, {0}},
	{"open-image", a_tool, NULL, NULL, NULL, {0}}, {"first-aid", a_tool, NULL, NULL, NULL, {0}},
	{"partition", a_tool, NULL, NULL, NULL, {0}}, {"erase", a_tool, NULL, NULL, NULL, {0}},
	{"restore", a_tool, NULL, NULL, NULL, {0}}, {"burn", a_tool, NULL, NULL, NULL, {0}},
	{"mount", a_tool, NULL, NULL, NULL, {0}}, {"eject", a_tool, NULL, NULL, NULL, {0}},
	{"info", a_tool, NULL, NULL, NULL, {0}}, {"close", a_close, NULL, NULL, NULL, {0}},
	{"quit", a_close, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Disk Utility", NULL, NULL},
	{"Hide Disk Utility", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Disk Utility", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"{New Image", NULL, NULL},
	{"Image from the Disk Chosen…", "app.image-from-disk", NULL}, {"Image from a Folder…", "app.image-from-folder", NULL},
	{"}", NULL, NULL},
	{"Open Image…", "app.open-image", NULL}, {"-", NULL, NULL}, {"Close", "app.close", "<Primary>w"},
	{"-", NULL, NULL}, {"Get Info", "app.info", "<Primary>i"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL},
	{"First Aid…", "app.first-aid", NULL}, {"Partition…", "app.partition", NULL}, {"Erase…", "app.erase", NULL},
	{"Restore…", "app.restore", NULL}, {"Burn…", "app.burn", NULL}, {"-", NULL, NULL},
	{"=", "mount", NULL}, {"Eject", "app.eject", "<Primary>e"},
};

static void menus_install(GtkApplication *app)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	g_menu_append(g4_menu_part(app, "mount"), "Unmount", "app.mount");
}

/* g4-wm draws the title bar in the toolbar's colour, with no line between: one band. */
static void on_realize_unified(GtkWidget *w, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(w), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}

void window_new(int width, int height)
{
	menus_install(GTK_APPLICATION(g_application_get_default()));
	win = gtk_application_window_new(GTK_APPLICATION(g_application_get_default()));
	g_signal_connect(win, "realize", G_CALLBACK(on_realize_unified), NULL);
	gtk_window_set_title(GTK_WINDOW(win), "Disk Utility");
	gtk_window_set_icon_name(GTK_WINDOW(win), "g4-diskutil");
	gtk_window_set_default_size(GTK_WINDOW(win), width, height);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "g4-diskutil");
	g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), v);
	gtk_box_pack_start(GTK_BOX(v), build_toolbar(), FALSE, FALSE, 0);
	GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_paned_pack1(GTK_PANED(paned), build_sidebar(), FALSE, FALSE);
	gtk_paned_pack2(GTK_PANED(paned), build_details(), TRUE, FALSE);
	gtk_box_pack_start(GTK_BOX(v), sheet_host(paned), TRUE, TRUE, 0);
	model_init(on_model_changed, NULL);
	sidebar_fill();
	gtk_widget_show_all(win);
	details_update();
	update_tools();
	g_timeout_add_seconds(5, usage_tick, NULL);
}

/* ---- Info: everything known about the chosen disk or volume ---- */

static void info_row(GtkWidget *g, int *row, const char *key, const char *val)
{
	if (!val || !*val)
		return;
	GtkWidget *k = label(key, "du-key", 1), *v = label(val, "du-info-val", 0);
	gtk_label_set_selectable(GTK_LABEL(v), TRUE);
	gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
	gtk_label_set_line_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_max_width_chars(GTK_LABEL(v), 40);
	gtk_widget_set_valign(k, GTK_ALIGN_START);
	gtk_grid_attach(GTK_GRID(g), k, 0, *row, 1, 1);
	gtk_grid_attach(GTK_GRID(g), v, 1, *row, 1, 1);
	(*row)++;
}

void info_start(const Item *it)
{
	if (!it || window_is_busy())
		return;
	const Item *d = item_disk(it);
	g_autofree char *title = g_strdup_printf("%s", it->name);
	Sheet *s = sheet_new(it, title, NULL);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(sw), 300);
	gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(sw), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(sw), "du-info-list");
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 5);
	gtk_grid_set_column_spacing(GTK_GRID(g), 12);
	gtk_container_add(GTK_CONTAINER(sw), g);
	int row = 0;
	g_autofree char *sub = subtitle(it), *size = fmt_size(it->size);
	g_autofree char *bytes = g_strdup_printf("%s (%'" G_GUINT64_FORMAT " bytes)", size, it->size);
	guint64 used = 0, avail = 0;
	gboolean have = FALSE;
	usage_now(it, &used, &avail, &have);
	g_autofree char *u = have ? fmt_size(used) : NULL, *a = have ? fmt_size(avail) : NULL;
	g_autofree char *off = !it->is_disk && !it->whole_fs ? g_strdup_printf("%'" G_GUINT64_FORMAT " bytes", it->offset) : NULL;
	g_autofree char *num = it->pnumber ? g_strdup_printf("%d", it->pnumber) : NULL;
	info_row(g, &row, "Name:", it->name);
	info_row(g, &row, "Type:", sub);
	info_row(g, &row, "Device:", it->device);
	info_row(g, &row, "Capacity:", bytes);
	info_row(g, &row, "Mount point:", it->mount);
	info_row(g, &row, "Used:", u);
	info_row(g, &row, "Available:", a);
	if (!it->is_disk) {
		info_row(g, &row, "File system:", fs_name(it->fstype, it->fsversion));
		info_row(g, &row, "Label:", it->label);
		info_row(g, &row, "UUID:", it->uuid);
		info_row(g, &row, "Partition number:", num);
		info_row(g, &row, "Partition type:", it->ptype);
		info_row(g, &row, "Partition name:", it->pname);
		info_row(g, &row, "Starts at:", off);
	} else
		info_row(g, &row, "Partition map:", table_name(d->table));
	info_row(g, &row, "Disk:", d->name);
	info_row(g, &row, "Connection:", d->connection);
	info_row(g, &row, "Vendor:", d->vendor);
	info_row(g, &row, "Model:", d->model);
	info_row(g, &row, "Serial number:", d->serial);
	info_row(g, &row, "Firmware:", d->revision);
	info_row(g, &row, "Disc:", d->disc);
	info_row(g, &row, "Image file:", d->backing);
	info_row(g, &row, "Removable:", d->removable ? "Yes" : "No");
	info_row(g, &row, "Read-only:", it->read_only ? "Yes" : "No");
	if (d->smart != SMART_NONE)
		info_row(g, &row, "S.M.A.R.T. status:", smart_word(d));
	g_autofree char *temp = d->smart_temp_mk ? g_strdup_printf("%.0f °C", d->smart_temp_mk / 1000.0 - 273.15) : NULL;
	g_autofree char *hours = d->smart_hours ? g_strdup_printf("%" G_GUINT64_FORMAT " hours", d->smart_hours) : NULL;
	info_row(g, &row, "Temperature:", temp);
	info_row(g, &row, "Powered on:", hours);
	info_row(g, &row, "G4 Linux:", it->locked ? it->locked : d->locked);
	gtk_box_pack_start(GTK_BOX(sheet_body(s)), sw, FALSE, FALSE, 0);
	sheet_button(s, "Done", TRUE, NULL, NULL);
	sheet_show(s);
}

/* For tests and screenshots: open a task's sheet as if its tool were clicked. */
void window_open_sheet(const char *name)
{
	const Item *it = window_selected();
	if (!strcmp(name, "erase") && it)
		erase_start(it);
	else if (!strcmp(name, "partition") && it)
		partition_start(it);
	else if (!strcmp(name, "firstaid") && it)
		first_aid_start(it);
	else if (!strcmp(name, "burn"))
		burn_start(it);
	else if (!strcmp(name, "restore") && it)
		restore_start(it);
	else if (!strcmp(name, "info") && it)
		info_start(it);
	else if (!strcmp(name, "newimage") && it)
		new_image_start(it, FALSE);
	else if (!strcmp(name, "newimage-folder"))
		new_image_start(NULL, TRUE);
	else if (!strcmp(name, "openimage"))
		open_image_start();
	else if (!strcmp(name, "eject") && it)
		do_eject(it);
	else if (!strcmp(name, "mount") && it)
		do_mount(it);
}
