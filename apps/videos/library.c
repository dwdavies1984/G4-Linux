/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The library window, as Catalina's TV app (light or dark, by the theme): Watch Now
 * (Continue Watching, with how far you got; Recently Added) and Library (every video in
 * ~/Videos and its folders, and the screen recordings on the Desktop), each a card with
 * its thumbnail, name and length. A card plays its video in a player window.
 *
 * The folders are read again when the window comes back to the front (they're small);
 * thumbnails come from the shared cache, or are made one at a time (thumbs.c).
 */
#include "videos.h"
#include "g4menu.h"

#include <glib/gstdio.h>
#include <math.h>
#include <string.h>
#include <time.h>

typedef struct {
	char *path, *name;
	gint64 mtime, size;
	gboolean recording, dvd, cd;
} Item;

static GtkWidget *win, *stack, *now_box, *lib_box, *search, *tabs[2], *menu_gl;
static GPtrArray *items;       /* Item */
static gint64 last_scan;

gboolean library_shown(void)
{
	return win != NULL;
}

static void item_free(Item *i)
{
	g_free(i->path);
	g_free(i->name);
	g_free(i);
}

static char *pretty(const char *path)
{
	g_autofree char *base = g_path_get_basename(path);
	const char *dot = strrchr(base, '.');
	return dot && dot != base ? g_strndup(base, (gsize)(dot - base)) : g_strdup(base);
}

/* ---- Finding them ---- */

static void add_file(GPtrArray *a, const char *path, gboolean recording)
{
	GStatBuf st;
	if (g_stat(path, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
		return;
	Item *i = g_new0(Item, 1);
	i->path = g_strdup(path);
	i->name = pretty(path);
	i->mtime = st.st_mtime;
	i->size = st.st_size;
	i->recording = recording;
	store_seen(path, i->mtime, i->size);
	g_ptr_array_add(a, i);
}

static void walk(GPtrArray *a, const char *dir, int depth)
{
	if (depth > 6)
		return;
	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d)
		return;
	const char *n;
	while ((n = g_dir_read_name(d))) {
		if (n[0] == '.')
			continue;
		g_autofree char *p = g_build_filename(dir, n, NULL);
		if (g_file_test(p, G_FILE_TEST_IS_DIR) && !g_file_test(p, G_FILE_TEST_IS_SYMLINK))
			walk(a, p, depth + 1);
		else if (is_video_name(n))
			add_file(a, p, g_str_has_prefix(n, "Screen Recording"));
	}
	g_dir_close(d);
}

static int newest_first(gconstpointer a, gconstpointer b)
{
	const Item *x = *(Item *const *)a, *y = *(Item *const *)b;
	return (x->mtime < y->mtime) - (x->mtime > y->mtime);
}

static void scan(void)
{
	if (items)
		g_ptr_array_unref(items);
	items = g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
	const char *vids = g_get_user_special_dir(G_USER_DIRECTORY_VIDEOS);
	g_autofree char *v = vids ? g_strdup(vids) : g_build_filename(g_get_home_dir(), "Videos", NULL);
	walk(items, v, 0);
	/* The Desktop's screen recordings (and other videos left there). */
	const char *desk = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
	g_autofree char *dk = desk ? g_strdup(desk) : g_build_filename(g_get_home_dir(), "Desktop", NULL);
	if (g_strcmp0(dk, v) && g_strcmp0(dk, g_get_home_dir())) {
		GDir *d = g_dir_open(dk, 0, NULL);
		const char *n;
		while (d && (n = g_dir_read_name(d)))
			if (n[0] != '.' && is_video_name(n)) {
				g_autofree char *p = g_build_filename(dk, n, NULL);
				add_file(items, p, TRUE);
			}
		if (d)
			g_dir_close(d);
	}
	g_ptr_array_sort(items, newest_first);
	/* What's in the drive, mounted or not: a DVD, an audio CD; first of all. */
	g_autoptr(GPtrArray) discs = disc_list();
	for (guint k = discs->len; k > 0; k--) {
		Disc *dc = discs->pdata[k - 1];
		Item *d = g_new0(Item, 1);
		d->path = dc->kind == DISC_CD ? g_strconcat("cdda://", dc->dev, NULL) : g_strdup(dc->dev);
		d->name = g_strdelimit(g_strdup(dc->label), "_", ' ');
		d->mtime = g_get_real_time() / G_USEC_PER_SEC;
		d->dvd = TRUE;
		d->cd = dc->kind == DISC_CD;
		g_ptr_array_insert(items, 0, d);
	}
	/* And a DVD's folder mounted from elsewhere (a disc image, say). */
	g_autofree char *mounts = NULL;
	if (g_file_get_contents("/proc/self/mounts", &mounts, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(mounts, "\n", -1);
		for (int i = 0; lines[i]; i++) {
			g_auto(GStrv) f = g_strsplit(lines[i], " ", 3);
			if (g_strv_length(f) < 2)
				continue;
			gboolean drive = FALSE;
			for (guint k = 0; k < discs->len; k++)
				drive |= !strcmp(((Disc *)discs->pdata[k])->dev, f[0]);
			g_autofree char *mp = g_strcompress(f[1]);
			if (!drive && (g_str_has_prefix(mp, "/media/") || g_str_has_prefix(mp, "/run/media/") || g_str_has_prefix(mp, "/mnt/")) &&
			    is_dvd(mp)) {
				Item *d = g_new0(Item, 1);
				d->path = g_strdup(mp);
				d->name = g_path_get_basename(mp);
				d->mtime = g_get_real_time() / G_USEC_PER_SEC;
				d->dvd = TRUE;
				g_ptr_array_insert(items, 0, d);
			}
		}
	}
	last_scan = g_get_monotonic_time();
}

/* ---- Cards ---- */

typedef struct {
	char *path;
	gint64 mtime;
	int w, h;
	gboolean progress, dvd, cd;
} Card;

static void card_free(gpointer data, GClosure *cl)
{
	(void)cl;
	Card *c = data;
	g_free(c->path);
	g_free(c);
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 1.5 * G_PI);
	cairo_close_path(cr);
}

static gboolean draw_card(GtkWidget *w, cairo_t *cr, Card *c)
{
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	double x = 3, y = 2, cw = W - 6, ch = H - 6;
	/* A soft shadow, then the picture in a rounded frame. */
	for (int i = 3; i >= 1; i--) {
		rounded(cr, x - i * .3, y + i * .7, cw + i * .6, ch + i * .3, 8);
		cairo_set_source_rgba(cr, 0, 0, 0, .05);
		cairo_fill(cr);
	}
	rounded(cr, x, y, cw, ch, 7);
	cairo_save(cr);
	cairo_clip(cr);
	Video *v = store_get(c->path);
	GdkPixbuf *pb = (v && v->audio_only) || c->dvd ? NULL : thumbs_get(c->path, c->mtime, cw > 128 ? 256 : 128);
	if (pb) {
		int pw = gdk_pixbuf_get_width(pb), ph = gdk_pixbuf_get_height(pb);
		double k = MAX(cw / pw, ch / ph);
		cairo_translate(cr, x + (cw - pw * k) / 2, y + (ch - ph * k) / 2);
		cairo_scale(cr, k, k);
		gdk_cairo_set_source_pixbuf(cr, pb, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
		cairo_paint(cr);
	} else {
		/* (none yet, or sound alone) */
		cairo_pattern_t *g = cairo_pattern_create_linear(0, y, 0, y + ch);
		cairo_pattern_add_color_stop_rgb(g, 0, .30, .32, .38);
		cairo_pattern_add_color_stop_rgb(g, 1, .16, .17, .21);
		cairo_set_source(cr, g);
		cairo_paint(cr);
		cairo_pattern_destroy(g);
		const char *icon = c->cd ? "media-optical-cd-audio-symbolic" : c->dvd ? "media-optical-dvd-symbolic"
				   : v && v->audio_only ? "audio-x-generic-symbolic" : "video-x-generic-symbolic";
		GtkIconInfo *ii = gtk_icon_theme_lookup_icon(gtk_icon_theme_get_default(), icon, 32, GTK_ICON_LOOKUP_FORCE_SYMBOLIC);
		GdkRGBA white = {1, 1, 1, .55};
		GdkPixbuf *ic = ii ? gtk_icon_info_load_symbolic(ii, &white, NULL, NULL, NULL, NULL, NULL) : NULL;
		if (ic) {
			gdk_cairo_set_source_pixbuf(cr, ic, x + (cw - 32) / 2, y + (ch - 32) / 2);
			cairo_paint(cr);
			g_object_unref(ic);
		}
		g_clear_object(&ii);
	}
	cairo_restore(cr);
	/* Its length, at the bottom right; how far you got, along the bottom. */
	if (v && v->duration > 0) {
		g_autofree char *t = time_words(v->duration, FALSE);
		PangoLayout *l = gtk_widget_create_pango_layout(w, t);
		PangoFontDescription *fd = pango_font_description_from_string("Inter Semi-Bold 8.5");
		pango_layout_set_font_description(l, fd);
		pango_font_description_free(fd);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		rounded(cr, x + cw - lw - 14, y + ch - lh - 10, lw + 8, lh + 2, 3);
		cairo_set_source_rgba(cr, 0, 0, 0, .55);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, x + cw - lw - 10, y + ch - lh - 9);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	if (c->progress && v && v->duration > 0 && v->position > 0) {
		double f = CLAMP(v->position / v->duration, 0, 1);
		rounded(cr, x + 10, y + ch - 7, cw - 20, 3, 1.5);
		cairo_set_source_rgba(cr, 1, 1, 1, .35);
		cairo_fill(cr);
		rounded(cr, x + 10, y + ch - 7, MAX(3, (cw - 20) * f), 3, 1.5);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill(cr);
	}
	return TRUE;
}

static gboolean on_card(GtkWidget *w, GdkEventButton *e, Card *c)
{
	(void)w;
	if (e->button == 1 && e->type == GDK_BUTTON_PRESS) {
		player_open(c->path);
		return TRUE;
	}
	return FALSE;
}

static char *when_words(gint64 t)
{
	time_t tt = (time_t)t;
	struct tm tm, nw;
	time_t now = time(NULL);
	localtime_r(&tt, &tm);
	localtime_r(&now, &nw);
	char buf[64];
	if (tm.tm_year == nw.tm_year && tm.tm_yday == nw.tm_yday)
		return g_strdup("Today");
	if (tm.tm_year == nw.tm_year && tm.tm_yday == nw.tm_yday - 1)
		return g_strdup("Yesterday");
	strftime(buf, sizeof buf, tm.tm_year == nw.tm_year ? "%-d %B" : "%-d %B %Y", &tm);
	return g_strdup(buf);
}

static GtkWidget *card(const Item *i, int w, gboolean progress)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	gtk_style_context_add_class(gtk_widget_get_style_context(box), "card");
	GtkWidget *ev = gtk_event_box_new();
	GtkWidget *pic = gtk_drawing_area_new();
	int h = (int)(w * 9 / 16.0);
	gtk_widget_set_size_request(pic, w + 6, h + 6);
	Card *c = g_new0(Card, 1);
	c->path = g_strdup(i->path);
	c->mtime = i->mtime;
	c->progress = progress;
	c->dvd = i->dvd;
	c->cd = i->cd;
	g_signal_connect_data(pic, "draw", G_CALLBACK(draw_card), c, card_free, 0);
	g_object_set_data(G_OBJECT(pic), "path", c->path);
	gtk_container_add(GTK_CONTAINER(ev), pic);
	g_signal_connect(ev, "button-press-event", G_CALLBACK(on_card), c);
	gtk_widget_set_tooltip_text(ev, i->path);
	gtk_box_pack_start(GTK_BOX(box), ev, FALSE, FALSE, 0);
	GtkWidget *t = gtk_label_new(i->name);
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(t), 1);
	gtk_widget_set_size_request(t, w, -1);
	gtk_style_context_add_class(gtk_widget_get_style_context(t), "card-title");
	gtk_widget_set_margin_start(t, 4);
	gtk_box_pack_start(GTK_BOX(box), t, FALSE, FALSE, 0);
	Video *v = store_get(i->path);
	g_autofree char *when = i->cd ? g_strdup("In the drive") : i->dvd ? g_strdup("DVD") : when_words(i->mtime);
	g_autofree char *left = progress && v && v->duration > 0 ? time_words(v->duration - v->position, FALSE) : NULL;
	g_autofree char *sub = left ? g_strdup_printf("%s left", left) : g_strdup(when);
	GtkWidget *s = gtk_label_new(sub);
	gtk_label_set_xalign(GTK_LABEL(s), 0);
	gtk_widget_set_margin_start(s, 4);
	gtk_style_context_add_class(gtk_widget_get_style_context(s), "card-sub");
	gtk_box_pack_start(GTK_BOX(box), s, FALSE, FALSE, 0);
	return box;
}

static GtkWidget *heading(const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "section");
	return l;
}

static GtkWidget *flow(void)
{
	GtkWidget *f = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(f), GTK_SELECTION_NONE);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(f), TRUE);
	gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(f), 18);
	gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(f), 14);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(f), 8);
	gtk_widget_set_valign(f, GTK_ALIGN_START);
	return f;
}

static void empty_box(GtkWidget *b)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(b));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
}

static gboolean matches(const Item *i, const char *q)
{
	if (!*q)
		return TRUE;
	g_autofree char *a = g_utf8_casefold(i->name, -1), *b = g_utf8_casefold(q, -1);
	return strstr(a, b) != NULL;
}

static void note(GtkWidget *box, const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
	gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
}

static void fill(void)
{
	if (!win)
		return;
	const char *q = gtk_entry_get_text(GTK_ENTRY(search));
	empty_box(now_box);
	empty_box(lib_box);
	/* Watch Now: what you're part-way through, latest first; then the newest. */
	GHashTable *in_continue = g_hash_table_new(g_str_hash, g_str_equal);
	GPtrArray *cont = g_ptr_array_new();
	for (guint k = 0; k < items->len; k++) {
		Item *i = items->pdata[k];
		Video *v = store_get(i->path);
		if (v && v->position > 0 && !v->finished && matches(i, q))
			g_ptr_array_add(cont, i);
	}
	/* (by when watched) */
	for (guint a = 0; a < cont->len; a++)
		for (guint b = a + 1; b < cont->len; b++) {
			Video *x = store_get(((Item *)cont->pdata[a])->path), *y = store_get(((Item *)cont->pdata[b])->path);
			if (y->watched > x->watched) {
				gpointer t = cont->pdata[a];
				cont->pdata[a] = cont->pdata[b];
				cont->pdata[b] = t;
			}
		}
	if (cont->len) {
		gtk_box_pack_start(GTK_BOX(now_box), heading("Continue Watching"), FALSE, FALSE, 0);
		GtkWidget *f = flow();
		for (guint k = 0; k < cont->len && k < 8; k++) {
			gtk_container_add(GTK_CONTAINER(f), card(cont->pdata[k], 236, TRUE));
			g_hash_table_add(in_continue, ((Item *)cont->pdata[k])->path);
		}
		gtk_box_pack_start(GTK_BOX(now_box), f, FALSE, FALSE, 0);
	}
	g_ptr_array_unref(cont);
	gint64 month_ago = g_get_real_time() / G_USEC_PER_SEC - 60 * 86400;
	GtkWidget *f = flow();
	int n = 0;
	for (guint k = 0; k < items->len && n < 12; k++) {
		Item *i = items->pdata[k];
		if (i->mtime < month_ago || g_hash_table_contains(in_continue, i->path) || !matches(i, q))
			continue;
		gtk_container_add(GTK_CONTAINER(f), card(i, 236, FALSE));
		n++;
	}
	g_hash_table_destroy(in_continue);
	if (n) {
		gtk_box_pack_start(GTK_BOX(now_box), heading("Recently Added"), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(now_box), f, FALSE, FALSE, 0);
	} else
		gtk_widget_destroy(f);
	if (!gtk_container_get_children(GTK_CONTAINER(now_box))) {
		gtk_box_pack_start(GTK_BOX(now_box), heading("Nothing to Watch Yet"), FALSE, FALSE, 0);
		note(now_box, *q ? "Nothing here has that in its name."
				: "Videos you put in your Videos folder, and screen recordings on your Desktop, show here.");
	}
	/* Library: Videos, then Screen Recordings. */
	for (int part = 0; part < 2; part++) {
		GtkWidget *g = flow();
		int count = 0;
		for (guint k = 0; k < items->len; k++) {
			Item *i = items->pdata[k];
			if (i->recording != (part == 1) || !matches(i, q))
				continue;
			gtk_container_add(GTK_CONTAINER(g), card(i, 188, FALSE));
			count++;
		}
		if (count) {
			gtk_box_pack_start(GTK_BOX(lib_box), heading(part ? "Screen Recordings" : "Videos"), FALSE, FALSE, 0);
			gtk_box_pack_start(GTK_BOX(lib_box), g, FALSE, FALSE, 0);
		} else
			gtk_widget_destroy(g);
	}
	if (!gtk_container_get_children(GTK_CONTAINER(lib_box))) {
		gtk_box_pack_start(GTK_BOX(lib_box), heading("No Videos"), FALSE, FALSE, 0);
		note(lib_box, "Put videos in your Videos folder to see them here. Screen recordings appear by themselves.");
	}
	gtk_widget_show_all(now_box);
	gtk_widget_show_all(lib_box);
	/* Every card's thumbnail (and length), one at a time in the background, newest first,
	 * as the cards are. */
	for (guint k = 0; k < items->len; k++)
		if (!((Item *)items->pdata[k])->dvd)
			thumbs_want(((Item *)items->pdata[k])->path, ((Item *)items->pdata[k])->mtime);
}

void library_refresh(void)
{
	if (win) {
		scan();
		fill();
	}
}

/* A thumbnail is ready: its card draws again. */
static void redraw_cards(GtkWidget *w, gpointer path)
{
	if (GTK_IS_DRAWING_AREA(w) && !g_strcmp0(g_object_get_data(G_OBJECT(w), "path"), path))
		gtk_widget_queue_draw(w);
	else if (GTK_IS_CONTAINER(w))
		gtk_container_forall(GTK_CONTAINER(w), redraw_cards, path);
}

static void on_thumb(const char *path)
{
	if (win)
		redraw_cards(win, (gpointer)path);
}

/* ---- The window ---- */

void open_file_dialog(GtkWindow *parent)
{
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Open", parent, GTK_FILE_CHOOSER_ACTION_OPEN, "Open", "Cancel");
	gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(fc), TRUE);
	GtkFileFilter *f = gtk_file_filter_new();
	gtk_file_filter_set_name(f, "Videos and sound");
	gtk_file_filter_add_mime_type(f, "video/*");
	gtk_file_filter_add_mime_type(f, "audio/*");
	gtk_file_filter_add_pattern(f, "*.m3u");
	gtk_file_filter_add_pattern(f, "*.m3u8");
	gtk_file_filter_add_pattern(f, "*.pls");
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), f);
	const char *vids = g_get_user_special_dir(G_USER_DIRECTORY_VIDEOS);
	if (vids)
		gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(fc), vids);
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
		GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(fc));
		for (GSList *l = files; l; l = l->next)
			player_open(l->data);
		g_slist_free_full(files, g_free);
	}
	g_object_unref(fc);
}

/* Open Location (QuickTime's): an address to stream (a radio station, a video on a
 * server), the last few kept to choose again. */
void open_location_dialog(GtkWindow *parent)
{
	GtkWidget *d = gtk_dialog_new_with_buttons("Open Location", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "Open", GTK_RESPONSE_ACCEPT, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_ACCEPT);
	GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(box), 14);
	gtk_box_set_spacing(GTK_BOX(box), 8);
	GtkWidget *l = gtk_label_new("Enter the address of a video or a radio station:");
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_box_pack_start(GTK_BOX(box), l, FALSE, FALSE, 0);
	GtkWidget *combo = gtk_combo_box_text_new_with_entry();
	for (int i = 0; vset.recent && vset.recent[i]; i++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), vset.recent[i]);
	GtkWidget *entry = gtk_bin_get_child(GTK_BIN(combo));
	gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "https://");
	gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(entry), 46);
	/* (an address on the clipboard: offered) */
	g_autofree char *clip = gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
	if (clip && is_url(g_strstrip(clip)) && !strchr(clip, '\n'))
		gtk_entry_set_text(GTK_ENTRY(entry), clip);
	gtk_box_pack_start(GTK_BOX(box), combo, FALSE, FALSE, 0);
	gtk_widget_show_all(d);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *url = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(entry))));
		if (*url && !strstr(url, "://")) {
			char *with = g_strconcat("https://", url, NULL);
			g_free(url);
			url = with;
		}
		if (is_url(url)) {
			/* (kept: the newest first, ten at most) */
			GPtrArray *keep = g_ptr_array_new();
			g_ptr_array_add(keep, g_strdup(url));
			for (int i = 0; vset.recent && vset.recent[i] && keep->len < 10; i++)
				if (strcmp(vset.recent[i], url))
					g_ptr_array_add(keep, g_strdup(vset.recent[i]));
			g_ptr_array_add(keep, NULL);
			g_strfreev(vset.recent);
			vset.recent = (char **)g_ptr_array_free(keep, FALSE);
			vset_save();
			player_open(url);
		}
	}
	gtk_widget_destroy(d);
}

/* A folder's videos, one after another (a playlist). */
void open_folder_dialog(GtkWindow *parent)
{
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Play a Folder", parent, GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
							       "Play", "Cancel");
	const char *vids = g_get_user_special_dir(G_USER_DIRECTORY_VIDEOS);
	if (vids)
		gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(fc), vids);
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *f = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
		if (f)
			player_open(f);
	}
	g_object_unref(fc);
}

/* QuickTime's File > New Screen Recording: the shell's Command-Shift-5 toolbar, set to
 * record. */
void new_screen_recording(void)
{
	const char *argv[] = {"g4-shell", "--open", "record", NULL};
	g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL);
}

static void on_tab(GtkToggleButton *b, gpointer u)
{
	if (gtk_toggle_button_get_active(b))
		gtk_stack_set_visible_child_name(GTK_STACK(stack), u);
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)e; (void)u;
	fill();
}

static void m_open(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	open_file_dialog(GTK_WINDOW(win));
}

static void m_location(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	open_location_dialog(GTK_WINDOW(win));
}

static void m_folder(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	open_folder_dialog(GTK_WINDOW(win));
}

static void m_record(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	new_screen_recording();
}

static void m_gl(GtkCheckMenuItem *m, gpointer u)
{
	if (!gtk_check_menu_item_get_active(m))
		return;
	vset.output = GPOINTER_TO_INT(u);
	vset_save();
}

/* ---- The menu bar's menus (g4menu.h): Videos' own (app.*), the library window's (win.*); a video's window
 * has its own (player.c), and what one hasn't is dimmed there ---- */

static void a_open(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; open_file_dialog(gtk_application_get_active_window(app)); }
static void a_location(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; open_location_dialog(gtk_application_get_active_window(app)); }
static void a_folder(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; open_folder_dialog(gtk_application_get_active_window(app)); }
static void a_record(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; new_screen_recording(); }
static void a_library(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; library_show(); }

/* View > Show Video With: from the next video opened */
static void a_output(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)u;
	int o = g_variant_get_int32(v);
	if (o < 0 || o > 3)
		return;
	vset.output = o;
	vset_save();
	g_simple_action_set_state(a, v);
}

static void w_close(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; if (win) gtk_window_close(GTK_WINDOW(win)); }
static void w_find(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(search); }
static void w_tab(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)u; int t = g_variant_get_int32(v); if (t == 0 || t == 1) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tabs[t]), TRUE); }

static const GActionEntry lib_actions[] = {
	{"close", w_close, NULL, NULL, NULL, {0}}, {"find", w_find, NULL, NULL, NULL, {0}},
	{"tab", w_tab, "i", NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Videos", NULL, NULL},
	{"Hide Videos", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Videos", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Screen Recording", "app.screen-recording", NULL}, {"-", NULL, NULL},
	{"Open File…", "app.open-file", "<Primary>o"}, {"Open Location…", "app.open-location", "<Primary>l"},
	{"Open Folder…", "app.open-folder", NULL}, {"-", NULL, NULL}, {"Close", "win.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL}, {"Find", "win.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"Watch Now", "win.tab(0)", "<Primary>1"}, {"Library", "win.tab(1)", "<Primary>2"},
	{"Show Library", "app.library", "<Primary><Shift>l"}, {"-", NULL, NULL},
	{"Full Screen", "win.fullscreen", "f"}, {"-", NULL, NULL},
	{"{Show Video With", NULL, NULL},
	{"Automatic", "app.output(0)", NULL}, {"XVideo (the graphics chip)", "app.output(1)", NULL},
	{"Software", "app.output(2)", NULL}, {"OpenGL", "app.output(3)", NULL},
	{"}", NULL, NULL},
	{"Controls", NULL, NULL},
	{"Play or Pause", "win.play-pause", "space"}, {"Go to Beginning", "win.beginning", "Home"}, {"-", NULL, NULL},
	{"Skip Back", "win.back", "Left"}, {"Skip Ahead", "win.ahead", "Right"}, {"-", NULL, NULL},
	{"Previous", "win.previous", "Page_Up"}, {"Next", "win.next", "Page_Down"}, {"-", NULL, NULL},
	{"Volume Up", "win.volume-up", "Up"}, {"Volume Down", "win.volume-down", "Down"}, {"Mute", "win.mute", "m"},
};

void videos_menus_install(void)
{
	const GActionEntry app_actions[] = {
		{"open-file", a_open, NULL, NULL, NULL, {0}}, {"open-location", a_location, NULL, NULL, NULL, {0}},
		{"open-folder", a_folder, NULL, NULL, NULL, {0}}, {"screen-recording", a_record, NULL, NULL, NULL, {0}},
		{"library", a_library, NULL, NULL, NULL, {0}}, {"output", NULL, "i", "0", a_output, {0}},
	};
	g_action_map_add_action_entries(G_ACTION_MAP(app), app_actions, G_N_ELEMENTS(app_actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "output")),
				  g_variant_new_int32(vset.output));
}

static gboolean on_focus(GtkWidget *w, GdkEventFocus *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	if (g_get_monotonic_time() - last_scan > 20 * G_USEC_PER_SEC)
		library_refresh();
	return FALSE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	if (!(e->state & GDK_CONTROL_MASK))
		return FALSE;
	if (e->keyval == GDK_KEY_o)
		open_file_dialog(GTK_WINDOW(win));
	else if (e->keyval == GDK_KEY_l)
		open_location_dialog(GTK_WINDOW(win));
	else if (e->keyval == GDK_KEY_f)
		gtk_widget_grab_focus(search);
	else if (e->keyval == GDK_KEY_w || e->keyval == GDK_KEY_q)
		gtk_window_close(GTK_WINDOW(win));
	else if (e->keyval == GDK_KEY_1 || e->keyval == GDK_KEY_2)
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tabs[e->keyval - GDK_KEY_1]), TRUE);
	else
		return FALSE;
	return TRUE;
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	if (!(gdk_window_get_state(gtk_widget_get_window(w)) & (GDK_WINDOW_STATE_MAXIMIZED | GDK_WINDOW_STATE_FULLSCREEN)))
		gtk_window_get_size(GTK_WINDOW(w), &vset.lib_w, &vset.lib_h);
	vset_save();
	store_save();
	return FALSE;
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	win = NULL;
	thumbs_ready = NULL;
}

static GtkWidget *page(GtkWidget **box)
{
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	*box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(*box), "page");
	gtk_container_add(GTK_CONTAINER(sw), *box);
	return sw;
}

static const char CSS[] =
	".videos-library .g4toolbar { padding: 6px 10px; background: shade(@theme_bg_color, 0.97); border-bottom: 1px solid alpha(@theme_fg_color, 0.14); }"
	".videos-library .tabs button { padding: 2px 18px; border-radius: 0; }"
	".videos-library .tabs button:first-child { border-radius: 6px 0 0 6px; }"
	".videos-library .tabs button:last-child { border-radius: 0 6px 6px 0; }"
	".videos-library .tabs button:checked { background: alpha(@theme_fg_color, 0.62); color: @theme_base_color; border-color: alpha(@theme_fg_color, 0.62); }"
	".videos-library .tabs button:checked label { color: @theme_base_color; }"
	".videos-library .page { background: @theme_base_color; padding: 14px 40px 30px; }"
	".videos-library scrolledwindow, .videos-library viewport { background: @theme_base_color; }"
	".videos-library .section { font-size: 18px; font-weight: 700; margin: 12px 0 6px; padding-top: 10px; }"
	".videos-library .card-title { font-size: 13px; font-weight: 500; }"
	".videos-library .card-sub { font-size: 11.5px; color: alpha(@theme_fg_color, 0.55); }"
	".videos-library flowboxchild { padding: 0; }";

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

void library_show(void)
{
	if (win) {
		gtk_window_present(GTK_WINDOW(win));
		return;
	}
	static gboolean css_done;
	if (!css_done) {
		g4_colour_fallback();
		GtkCssProvider *css = gtk_css_provider_new();
		gtk_css_provider_load_from_data(css, CSS, -1, NULL);
		gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
							  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
		g_object_unref(css);
		css_done = TRUE;
	}
	win = gtk_application_window_new(app);
	g_action_map_add_action_entries(G_ACTION_MAP(win), lib_actions, G_N_ELEMENTS(lib_actions), NULL);
	gtk_window_set_title(GTK_WINDOW(win), "Videos");
	gtk_window_set_icon_name(GTK_WINDOW(win), "g4-videos");
	gtk_window_set_default_size(GTK_WINDOW(win), vset.lib_w, vset.lib_h);
	gtk_style_context_add_class(gtk_widget_get_style_context(win), "videos-library");
	g_signal_connect(win, "delete-event", G_CALLBACK(on_delete), NULL);
	g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(win, "focus-in-event", G_CALLBACK(on_focus), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), outer);
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "g4toolbar");
	GtkWidget *mb = gtk_menu_button_new();
	gtk_button_set_image(GTK_BUTTON(mb), gtk_image_new_from_icon_name("open-menu-symbolic", GTK_ICON_SIZE_MENU));
	gtk_widget_set_tooltip_text(mb, "More");
	gtk_widget_set_can_focus(mb, FALSE);
	GtkWidget *menu = gtk_menu_new();
	GtkWidget *mi = gtk_menu_item_new_with_label("Open File…");
	g_signal_connect(mi, "activate", G_CALLBACK(m_open), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	mi = gtk_menu_item_new_with_label("Open Location…");
	g_signal_connect(mi, "activate", G_CALLBACK(m_location), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	mi = gtk_menu_item_new_with_label("Open Folder…");
	g_signal_connect(mi, "activate", G_CALLBACK(m_folder), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	mi = gtk_menu_item_new_with_label("New Screen Recording");
	g_signal_connect(mi, "activate", G_CALLBACK(m_record), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
	menu_gl = gtk_menu_item_new_with_label("Show Video With");
	GtkWidget *sub = gtk_menu_new();
	static const char *const outs[] = {"Automatic", "XVideo (the graphics chip)", "Software", "OpenGL"};
	GSList *grp = NULL;
	for (int i = 0; i < 4; i++) {
		GtkWidget *r = gtk_radio_menu_item_new_with_label(grp, outs[i]);
		grp = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(r));
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(r), vset.output == i);
		g_signal_connect(r, "toggled", G_CALLBACK(m_gl), GINT_TO_POINTER(i));
		gtk_menu_shell_append(GTK_MENU_SHELL(sub), r);
	}
	gtk_widget_set_tooltip_text(menu_gl, "From the next video opened. Automatic: XVideo where there is, else software.");
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(menu_gl), sub);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), menu_gl);
	gtk_widget_show_all(menu);
	gtk_menu_button_set_popup(GTK_MENU_BUTTON(mb), menu);
	gtk_box_pack_start(GTK_BOX(bar), mb, FALSE, FALSE, 0);
	GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(tb), "linked");
	gtk_style_context_add_class(gtk_widget_get_style_context(tb), "tabs");
	static const char *const names[2] = {"Watch Now", "Library"}, *const pages[2] = {"now", "library"};
	GSList *group = NULL;
	for (int i = 0; i < 2; i++) {
		tabs[i] = gtk_radio_button_new_with_label(group, names[i]);
		group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(tabs[i]));
		gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(tabs[i]), FALSE);
		gtk_widget_set_can_focus(tabs[i], FALSE);
		g_signal_connect(tabs[i], "toggled", G_CALLBACK(on_tab), (gpointer)pages[i]);
		gtk_box_pack_start(GTK_BOX(tb), tabs[i], FALSE, FALSE, 0);
	}
	gtk_box_set_center_widget(GTK_BOX(bar), tb);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(search), 16);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_end(GTK_BOX(bar), search, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), bar, FALSE, FALSE, 0);
	stack = gtk_stack_new();
	gtk_stack_add_named(GTK_STACK(stack), page(&now_box), "now");
	gtk_stack_add_named(GTK_STACK(stack), page(&lib_box), "library");
	gtk_box_pack_start(GTK_BOX(outer), stack, TRUE, TRUE, 0);
	thumbs_ready = on_thumb;
	scan();
	fill();
	gtk_widget_show_all(win);
	/* (nothing focused to begin with: no cursor blinking in the search field) */
	gtk_window_set_focus(GTK_WINDOW(win), NULL);
	last_scan = g_get_monotonic_time();
	if (timing_from) {
		g_printerr("g4-videos: the library of %u shown %d ms after starting\n", items->len,
			   (int)((g_get_monotonic_time() - timing_from) / 1000));
		timing_from = 0;
	}
}
