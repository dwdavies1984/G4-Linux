/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * badges.h: counts on the Dock's icons (G4 Linux 27), as Mail's unread.
 *
 * Any program can put one there the way Linux docks understand: the session bus signal
 * com.canonical.Unity.LauncherEntry "Update" (from any object; Mail's is
 * /org/g4linux/Mail/launcher), carrying "application://NAME.desktop" and properties,
 * of which count (int64) and count-visible (boolean) are used. The badge is the Dock item
 * whose program is NAME: its Match= or its command. It goes when count-visible is false
 * or the program leaves the bus.
 *
 * A red rounded badge at the icon's top right, with the count in white, as the Mac's.
 * Nothing runs for it but the bus's own listening.
 *
 * Included by g4-shell.c after stacks.h; badges_start() at the Dock's making.
 */

typedef struct {
	char *app;               /* "g4-mail" */
	char *sender;            /* who said so, on the bus (":1.42") */
	gint64 count;
	gboolean visible;
} Badge;

static GHashTable *badges;   /* app -> Badge */
static GHashTable *badge_watch; /* sender -> watch id */
static GDBusConnection *badge_bus;

static void badge_free(gpointer p)
{
	Badge *b = p;
	g_free(b->app);
	g_free(b->sender);
	g_free(b);
}

/* The badge for a Dock item: by its Match= names, then its command's program. */
static Badge *badge_for(Item *it)
{
	if (!badges || !g_hash_table_size(badges))
		return NULL;
	for (char **m = it->match; m && *m; m++) {
		g_autofree char *low = g_ascii_strdown(*m, -1);
		Badge *b = g_hash_table_lookup(badges, low);
		if (b)
			return b;
	}
	if (it->cmd) {
		g_autofree char *prog = program_of(it->cmd);
		if (prog)
			return g_hash_table_lookup(badges, prog);
	}
	return NULL;
}

/* A badge, kept on the X server by its count and size: drawn into its own picture once
 * (a Pango layout, rounded paths), not on every frame of the Dock, where the paths were
 * filled by the X server on the processor and slowed every frame of magnification. */
typedef struct { cairo_surface_t *pic; int w; } BadgePic;
static GHashTable *badge_pics;

static void badge_pic_free(gpointer p) { BadgePic *k = p; cairo_surface_destroy(k->pic); g_free(k); }

static void badge_draw(cairo_t *cr, Item *it, double x, double y, double size)
{
	Badge *b = badge_for(it);
	if (!b || !b->visible || b->count <= 0)
		return;
	g_autofree char *text = b->count > 99999 ? g_strdup("99999+") : g_strdup_printf("%" G_GINT64_FORMAT, b->count);
	int d = (int)lround(MAX(14, size * .40));
	if (!badge_pics)
		badge_pics = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, badge_pic_free);
	if (g_hash_table_size(badge_pics) > 64)
		g_hash_table_remove_all(badge_pics);
	g_autofree char *key = g_strdup_printf("%s|%d", text, d);
	BadgePic *kept = g_hash_table_lookup(badge_pics, key);
	cairo_surface_t *pic = kept ? kept->pic : NULL;
	int w = kept ? kept->w : 0;
	if (!kept) {
		PangoLayout *l = gtk_widget_create_pango_layout(dock, text);
		g_autofree char *font = g_strdup_printf("Inter Bold %.1fpx", d * .62);
		PangoFontDescription *fd = pango_font_description_from_string(font);
		pango_layout_set_font_description(l, fd);
		pango_font_description_free(fd);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		w = (int)ceil(MAX(d, lw + d * .55));
		/* (A pixel round it for the hairline, one more below for the shadow.) */
		pic = cairo_surface_create_similar(cairo_get_target(cr), CAIRO_CONTENT_COLOR_ALPHA, w + 2, d + 3);
		cairo_t *c = cairo_create(pic);
		cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
		cairo_set_source_rgba(c, 0, 0, 0, 0);
		cairo_paint(c);
		cairo_set_operator(c, CAIRO_OPERATOR_OVER);
		/* A soft shadow, the red, a hairline of white; the count. */
		rounded(c, 1, 2, w, d, d / 2.0);
		cairo_set_source_rgba(c, 0, 0, 0, .25);
		cairo_fill(c);
		rounded(c, 1, 1, w, d, d / 2.0);
		cairo_set_source_rgb(c, 1, .23, .19);
		cairo_fill_preserve(c);
		cairo_set_source_rgba(c, 1, 1, 1, .35);
		cairo_set_line_width(c, 1);
		cairo_stroke(c);
		cairo_set_source_rgb(c, 1, 1, 1);
		cairo_move_to(c, 1 + (w - lw) / 2.0, 1 + (d - lh) / 2.0);
		pango_cairo_show_layout(c, l);
		cairo_destroy(c);
		g_object_unref(l);
		kept = g_new(BadgePic, 1);
		kept->pic = pic;
		kept->w = w;
		g_hash_table_insert(badge_pics, g_strdup(key), kept);
	}
	double bx = x + size - w * .78, by = y - d * .18;
	cairo_set_source_surface(cr, pic, round(bx) - 1, round(by) - 1);
	cairo_paint(cr);
}

/* "application://g4-mail.desktop" -> "g4-mail" */
static char *badge_app(const char *uri)
{
	const char *s = g_str_has_prefix(uri, "application://") ? uri + strlen("application://") : uri;
	char *app = g_ascii_strdown(s, -1);
	if (g_str_has_suffix(app, ".desktop"))
		app[strlen(app) - strlen(".desktop")] = 0;
	return app;
}

static void badge_vanished(GDBusConnection *c, const char *name, gpointer u)
{
	(void)c; (void)u;
	/* The program left the bus: its badges go with it. */
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, badges);
	while (g_hash_table_iter_next(&it, &k, &v))
		if (!g_strcmp0(((Badge *)v)->sender, name))
			g_hash_table_iter_remove(&it);
	guint id = GPOINTER_TO_UINT(g_hash_table_lookup(badge_watch, name));
	g_hash_table_remove(badge_watch, name);
	if (id)
		g_bus_unwatch_name(id);
	if (dock)
		gtk_widget_queue_draw(dock);
}

static void badge_update(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *signal,
			 GVariant *args, gpointer u)
{
	(void)c; (void)path; (void)iface; (void)signal; (void)u;
	if (!g_variant_is_of_type(args, G_VARIANT_TYPE("(sa{sv})")))
		return;
	const char *uri;
	g_autoptr(GVariant) props = NULL;
	g_variant_get(args, "(&s@a{sv})", &uri, &props);
	g_autofree char *app = badge_app(uri);
	if (!*app)
		return;
	Badge *b = g_hash_table_lookup(badges, app);
	if (!b) {
		b = g_new0(Badge, 1);
		b->app = g_strdup(app);
		g_hash_table_insert(badges, b->app, b);
	}
	gint64 count;
	gboolean visible;
	if (g_variant_lookup(props, "count", "x", &count))
		b->count = count;
	if (g_variant_lookup(props, "count-visible", "b", &visible))
		b->visible = visible;
	if (g_strcmp0(b->sender, sender)) {
		g_free(b->sender);
		b->sender = g_strdup(sender);
	}
	if (sender && !g_hash_table_contains(badge_watch, sender)) {
		guint id = g_bus_watch_name_on_connection(badge_bus, sender, G_BUS_NAME_WATCHER_FLAGS_NONE, NULL, badge_vanished,
							  NULL, NULL);
		g_hash_table_insert(badge_watch, g_strdup(sender), GUINT_TO_POINTER(id));
	}
	if (dock)
		gtk_widget_queue_draw(dock);
}

static void badges_start(void)
{
	badge_bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if (!badge_bus)
		return;
	badges = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, badge_free);
	badge_watch = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_dbus_connection_signal_subscribe(badge_bus, NULL, "com.canonical.Unity.LauncherEntry", "Update", NULL, NULL,
					   G_DBUS_SIGNAL_FLAGS_NONE, badge_update, NULL, NULL);
}
