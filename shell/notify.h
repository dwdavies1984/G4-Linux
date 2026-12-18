/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * notify.h: notifications, in the menu bar's own process (g4-shell), in place of dunst.
 *
 * The freedesktop notification service (org.freedesktop.Notifications, version 1.2):
 * programs' notifications come in as banners at the top right, under the menu bar,
 * as the Mac shows them: the program's icon, the summary and the body, the actions as
 * buttons. A banner slides in, stays five seconds (or as long as it asked; critical
 * ones until they're dismissed, and none while the pointer rests on it), and a click
 * dismisses it, doing its default action if it has one. Up to four stack, newest on
 * top. The day's notifications are listed from the menu bar's right-hand end.
 *
 * Also the menu bar's side of the lock screen (g4-lock, which says on the root window
 * whether it's locked): no banners while the screen is locked or the screen saver is
 * up (they go in the list), and the menus and popovers close when it locks, so it
 * can take the keyboard and pointer.
 *
 * Nothing a program sends is trusted: text is cut to length, markup is kept to bold,
 * italic and underline, pictures are size-checked, and files are read only if they
 * are ordinary files of a sensible size. A program sending hundreds gets no banners,
 * only the list.
 *
 * A notification can carry progress, as the specification's "value" hint (0 to 100): a
 * bar along its banner, updated in place (replaces_id) without the banner moving, and the
 * banner stays up while it runs. g4-shell's own (a screen recording being saved) use
 * note_send() and note_progress(), with actions answered here rather than over the bus.
 *
 * Included by g4-shell.c (after the popovers' helpers); notify_bar_item() adds the
 * menu bar's item and starts the service.
 */

#define NOTE_W 340              /* a banner's width */
#define NOTE_GAP 8
#define NOTE_MAX 4              /* banners at once */
#define NOTE_ICON 40
#define NOTE_HISTORY 100        /* the day's list, at most */
#define NOTE_OPEN 200           /* notifications open at once, at most */

typedef struct {
	guint id;
	char *app, *summary, *body;     /* body: safe Pango markup */
	char *icon;                     /* a theme icon's name, or NULL */
	GdkPixbuf *image;               /* or a picture of its own */
	char **actions;                 /* key, label, key, label... */
	int timeout;                    /* ms; 0: until dismissed */
	gboolean transient, resident;
	gint64 when;                    /* g_get_real_time() */
	GtkWidget *banner;
	guint expire;
	gint64 expire_at;               /* while paused (the pointer on it), how long was left */
	int x, y, tx, ty;               /* where the banner is, and where it's going */
	gboolean leaving;
	int value;                      /* progress, 0-100 (the "value" hint), or -1 */
	GtkWidget *bar;                 /* its progress bar, in the banner */
	void (*act)(const char *key, gpointer data);   /* g4-shell's own: what its actions do */
	gpointer act_data;
	GDestroyNotify act_free;
} Note;

typedef struct {
	char *app, *summary, *body, *icon;
	GdkPixbuf *image;
	gint64 when;
	guint id;
} Past;

static GDBusConnection *note_bus;
static GHashTable *notes;               /* id -> Note: those still open */
static GList *note_shown;               /* the banners, top first */
static GQueue note_past = G_QUEUE_INIT; /* today's, newest first */
static guint note_next_id = 1, note_anim;
static gboolean note_unread, note_hidden;
static GtkWidget *note_area, *note_pop, *note_list;
static gint64 note_burst_start;
static int note_burst;

static const char NOTE_XML[] =
	"<node><interface name='org.freedesktop.Notifications'>"
	"<method name='GetCapabilities'><arg type='as' direction='out'/></method>"
	"<method name='Notify'><arg type='s' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='in'/>"
	"<arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='as' direction='in'/>"
	"<arg type='a{sv}' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='out'/></method>"
	"<method name='CloseNotification'><arg type='u' direction='in'/></method>"
	"<method name='GetServerInformation'><arg type='s' direction='out'/><arg type='s' direction='out'/>"
	"<arg type='s' direction='out'/><arg type='s' direction='out'/></method>"
	"<signal name='NotificationClosed'><arg type='u'/><arg type='u'/></signal>"
	"<signal name='ActionInvoked'><arg type='u'/><arg type='s'/></signal>"
	"</interface></node>";

static const char *NOTE_CSS =
	".g4-note { background: transparent; }"
	".g4-note .g4-note-app { color: @g4_text_secondary; font-family: Inter; font-size: 11px; font-weight: 500; }"
	".g4-note .g4-note-title { color: @g4_text; font-family: Inter; font-size: 13px; font-weight: 600; }"
	".g4-note .g4-note-body { color: mix(@g4_text, @g4_text_secondary, 0.36); font-family: Inter; font-size: 12px; }"
	".g4-note button { min-height: 18px; padding: 2px 12px; font-family: Inter; font-size: 12px; }"
	".g4-note progressbar { margin-top: 6px; }"
	".g4-note progressbar trough { min-height: 4px; border-radius: 2px; background: rgba(0,0,0,.12); border: none; }"
	".g4-note progressbar progress { min-height: 4px; border-radius: 2px; background: @g4_accent; border: none; }"
	".g4-notes { padding: 4px 0; }"
	".g4-notes .g4-note-head { font-family: Inter; font-size: 13px; font-weight: 600; color: @g4_text; padding: 6px 14px; }"
	".g4-notes .g4-note-item { padding: 7px 14px; border-top: 1px solid mix(@g4_separator, @g4_content, 0.2); }"
	".g4-notes .g4-note-app { color: @g4_text_secondary; font-size: 11px; }"
	".g4-notes .g4-note-title { color: @g4_text; font-size: 13px; font-weight: 600; }"
	".g4-notes .g4-note-body { color: mix(@g4_text, @g4_text_secondary, 0.36); font-size: 12px; }"
	".g4-notes .g4-note-none { color: mix(@g4_text_secondary, @g4_text_tertiary, 0.58); font-size: 13px; padding: 18px 14px; }"
	".g4-notes button { min-height: 16px; padding: 1px 9px; font-size: 12px; }";

/* ---- Making what programs send safe ---- */

static char *note_cut(const char *s, glong chars)
{
	if (!s)
		return g_strdup("");
	if (!g_utf8_validate(s, -1, NULL))
		return g_strdup("");
	if (g_utf8_strlen(s, -1) <= chars)
		return g_strdup(s);
	g_autofree char *part = g_utf8_substring(s, 0, chars - 1);
	return g_strconcat(part, "…", NULL);
}

/* The body's markup: <b>, <i> and <u> kept, links and pictures as their text, line
 * breaks as new lines, anything else shown as it was typed. If what's left isn't
 * well-formed, plain text. */
static char *note_markup(const char *in)
{
	GString *o = g_string_new(NULL);
	static const char *keep[] = {"<b>", "</b>", "<i>", "</i>", "<u>", "</u>"};
	for (const char *p = in; *p;) {
		if (*p == '<') {
			gboolean done = FALSE;
			for (guint k = 0; k < G_N_ELEMENTS(keep) && !done; k++)
				if (!g_ascii_strncasecmp(p, keep[k], strlen(keep[k]))) {
					g_string_append(o, keep[k]);
					p += strlen(keep[k]);
					done = TRUE;
				}
			if (!done && (!g_ascii_strncasecmp(p, "<br>", 4) || !g_ascii_strncasecmp(p, "<br/>", 5))) {
				g_string_append_c(o, '\n');
				p += p[3] == '>' ? 4 : 5;
				done = TRUE;
			}
			if (!done && (!g_ascii_strncasecmp(p, "<a ", 3) || !g_ascii_strncasecmp(p, "</a>", 4) ||
				      !g_ascii_strncasecmp(p, "<img", 4))) {
				const char *e = strchr(p, '>');
				if (e) {
					p = e + 1;
					done = TRUE;
				}
			}
			if (!done) {
				g_string_append(o, "&lt;");
				p++;
			}
		} else if (*p == '&') {
			const char *e = p + 1;
			while (*e && (g_ascii_isalnum(*e) || *e == '#') && e - p < 10)
				e++;
			if (*e == ';' && e > p + 1)
				g_string_append_len(o, p, e + 1 - p), p = e + 1;
			else
				g_string_append(o, "&amp;"), p++;
		} else if (*p == '>') {
			g_string_append(o, "&gt;");
			p++;
		} else {
			g_string_append_c(o, *p++);
		}
	}
	char *s = g_string_free(o, FALSE);
	if (pango_parse_markup(s, -1, 0, NULL, NULL, NULL, NULL))
		return s;
	g_free(s);
	/* Not well-formed: the text without any tags. */
	GString *plain = g_string_new(NULL);
	for (const char *p = in; *p; p++) {
		if (*p == '<') {
			const char *e = strchr(p, '>');
			if (e) {
				p = e;
				continue;
			}
		}
		g_string_append_c(plain, *p);
	}
	char *t = g_markup_escape_text(plain->str, -1);
	g_string_free(plain, TRUE);
	return t;
}

/* A picture file a program names: an ordinary file of at most 8 MB and 25
 * megapixels, scaled as it's read. */
static void note_size(GdkPixbufLoader *l, int w, int h, gpointer data)
{
	gboolean *big = data;
	if (w <= 0 || h <= 0 || (gint64)w * h > 25000000) {
		*big = TRUE;
		gdk_pixbuf_loader_set_size(l, 1, 1);
		return;
	}
	double k = MIN(1.0, (double)NOTE_ICON * 2 / MAX(w, h));
	gdk_pixbuf_loader_set_size(l, MAX(1, (int)(w * k)), MAX(1, (int)(h * k)));
}

static GdkPixbuf *note_file(const char *name)
{
	g_autofree char *path = g_str_has_prefix(name, "file://") ? g_filename_from_uri(name, NULL, NULL) : g_strdup(name);
	struct stat st;
	if (!path || path[0] != '/' || stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size > (8 << 20))
		return NULL;
	g_autofree char *data = NULL;
	gsize len;
	if (!g_file_get_contents(path, &data, &len, NULL))
		return NULL;
	GdkPixbufLoader *l = gdk_pixbuf_loader_new();
	gboolean big = FALSE;
	g_signal_connect(l, "size-prepared", G_CALLBACK(note_size), &big);
	gboolean ok = gdk_pixbuf_loader_write(l, (guchar *)data, len, NULL);
	ok = gdk_pixbuf_loader_close(l, NULL) && ok;
	GdkPixbuf *p = ok && !big ? gdk_pixbuf_loader_get_pixbuf(l) : NULL;
	if (p)
		g_object_ref(p);
	g_object_unref(l);
	return p;
}

/* "image-data": (iiibiiay), checked against its own size before it's believed. */
static GdkPixbuf *note_image_data(GVariant *v)
{
	if (!g_variant_is_of_type(v, G_VARIANT_TYPE("(iiibiiay)")))
		return NULL;
	gint32 w, h, rs, bits, ch;
	gboolean alpha;
	g_autoptr(GVariant) data = NULL;
	g_variant_get(v, "(iiibii@ay)", &w, &h, &rs, &alpha, &bits, &ch, &data);
	gsize len = g_variant_get_size(data);
	if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || bits != 8 || ch != (alpha ? 4 : 3) ||
	    rs < w * ch || (gsize)rs * (h - 1) + (gsize)w * ch > len)
		return NULL;
	GBytes *b = g_bytes_new(g_variant_get_data(data), len);
	GdkPixbuf *p = gdk_pixbuf_new_from_bytes(b, GDK_COLORSPACE_RGB, alpha, 8, w, h, rs);
	g_bytes_unref(b);
	return p;
}

/* The icon a desktop entry names (the hint "desktop-entry": "org.g4linux.Files"). */
static char *note_desktop_icon(const char *entry)
{
	if (!entry || !*entry || strchr(entry, '/') || strlen(entry) > 128)
		return NULL;
	g_autofree char *file = g_strconcat("applications/", entry, ".desktop", NULL);
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_data_dirs(k, file, NULL, G_KEY_FILE_NONE, NULL))
		return NULL;
	return g_key_file_get_string(k, "Desktop Entry", "Icon", NULL);
}

static GdkPixbuf *note_icon_pixbuf(const char *icon, GdkPixbuf *image, int size)
{
	if (image) {
		int w = gdk_pixbuf_get_width(image), h = gdk_pixbuf_get_height(image);
		double k = (double)size / MAX(w, h);
		return gdk_pixbuf_scale_simple(image, MAX(1, w * k), MAX(1, h * k), GDK_INTERP_BILINEAR);
	}
	GtkIconTheme *t = gtk_icon_theme_get_default();
	if (icon && *icon && !strchr(icon, '/')) {
		GdkPixbuf *p = gtk_icon_theme_load_icon(t, icon, size, GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
		if (p)
			return p;
	}
	return gtk_icon_theme_load_icon(t, "dialog-information", size, GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
}

/* ---- The lock screen ---- */

/* g4-lock's word on the root window: "unlocked", "saver", "locking" or "locked". */
static gboolean note_screen_locked(void)
{
	Atom type;
	int format;
	unsigned long n = 0, left;
	unsigned char *v = NULL;
	gboolean locked = FALSE;
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	if (XGetWindowProperty(dpy, root, atom("_G4_LOCK_STATE"), 0, 8, False, XA_STRING, &type, &format, &n, &left, &v) == Success && v)
		locked = !(n == 8 && !memcmp(v, "unlocked", 8));
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	if (v)
		XFree(v);
	return locked;
}

/* Every menu and popover of ours closed, and our hold on the pointer let go: the
 * lock screen needs them. */
static void note_close_menus(void)
{
	GList *tops = gtk_window_list_toplevels();
	for (GList *l = tops; l; l = l->next) {
		GtkWidget *w = l->data;
		if (!gtk_widget_get_visible(w))
			continue;
		GtkWidget *child = gtk_bin_get_child(GTK_BIN(w));
		if (child && GTK_IS_MENU(child)) {
			GtkWidget *item = gtk_menu_get_attach_widget(GTK_MENU(child));
			GtkWidget *shell = item ? gtk_widget_get_parent(item) : NULL;
			if (shell && GTK_IS_MENU_SHELL(shell))
				gtk_menu_shell_deactivate(GTK_MENU_SHELL(shell));
			else
				gtk_menu_popdown(GTK_MENU(child));
		} else if (gtk_style_context_has_class(gtk_widget_get_style_context(w), "g4-pop")) {
			gtk_grab_remove(w);
			gtk_widget_hide(w);
		}
	}
	g_list_free(tops);
	gdk_seat_ungrab(gdk_display_get_default_seat(gdk_display_get_default()));
	gdk_display_flush(gdk_display_get_default());
}

/* ---- Banners ---- */

static void note_closed(Note *n, guint reason);

static void note_emit(const char *signal, GVariant *args)
{
	if (note_bus)
		g_dbus_connection_emit_signal(note_bus, NULL, "/org/freedesktop/Notifications",
					      "org.freedesktop.Notifications", signal, args, NULL);
	else
		g_variant_unref(g_variant_ref_sink(args));
}

static gboolean note_step(gpointer u)
{
	(void)u;
	gboolean moving = FALSE;
	for (GList *l = note_shown; l; l = l->next) {
		Note *n = l->data;
		int dx = n->tx - n->x, dy = n->ty - n->y;
		if (dx || dy) {
			/* Two fifths of the way each frame, and at least a pixel. */
			int sx = dx * 2 / 5, sy = dy * 2 / 5;
			n->x += sx ? sx : dx;
			n->y += sy ? sy : dy;
			gtk_window_move(GTK_WINDOW(n->banner), MX + n->x, MY + n->y);   /* (on the main display) */
			moving = TRUE;
		}
	}
	/* Those sliding out, gone once they're off the screen (destroying the banner
	 * frees its stand-in too). */
	for (GList *l = note_shown; l;) {
		Note *n = l->data;
		l = l->next;
		if (n->leaving && n->x >= n->tx) {
			GtkWidget *b = n->banner;
			note_shown = g_list_remove(note_shown, n);
			gtk_widget_destroy(b);
		}
	}
	if (!moving)
		note_anim = 0;
	return moving ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

/* Where each banner belongs: under the menu bar at the right, one under another. */
static void note_place(void)
{
	int y = BAR + NOTE_GAP;
	for (GList *l = note_shown; l; l = l->next) {
		Note *n = l->data;
		if (n->leaving)
			continue;
		GtkAllocation a;
		gtk_widget_get_allocation(n->banner, &a);
		n->tx = SW - NOTE_W - 10;
		n->ty = y;
		y += MAX(a.height, 40) + NOTE_GAP;
	}
	if (!note_anim)
		note_anim = g_timeout_add(16, note_step, NULL);
}

static void note_unbanner(Note *n)
{
	if (n->expire)
		g_source_remove(n->expire);
	n->expire = 0;
	if (!n->banner)
		return;
	/* Slides out to the right: a copy of its place, as the note itself may be freed. */
	Note *ghost = g_new0(Note, 1);
	ghost->banner = n->banner;
	ghost->x = n->x;
	ghost->y = n->y;
	ghost->ty = n->y;
	ghost->tx = SW + 20;
	ghost->leaving = TRUE;
	GList *at = g_list_find(note_shown, n);
	g_object_set_data_full(G_OBJECT(ghost->banner), "g4-ghost", ghost, g_free);
	n->banner = NULL;
	if (!at) {
		gtk_widget_destroy(ghost->banner);
		return;
	}
	at->data = ghost;
	note_place();
}

static gboolean note_expired(gpointer u)
{
	Note *n = u;
	n->expire = 0;
	note_closed(n, 1);
	return G_SOURCE_REMOVE;
}

static void note_arm(Note *n, int ms)
{
	if (n->expire)
		g_source_remove(n->expire);
	n->expire = ms > 0 ? g_timeout_add(ms, note_expired, n) : 0;
	n->expire_at = ms > 0 ? g_get_monotonic_time() + (gint64)ms * 1000 : 0;
}

static gboolean note_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	gboolean glass = gdk_screen_is_composited(gtk_widget_get_screen(w));
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	rounded(cr, .5, .5, W - 1, H - 1, 12);
	/* Over the frosted desktop (g4glass.h: the compositor draws it under the banner), a thinner tint. */
	set_look(cr, 0xf6f6f8, 0x2c2c2e, g4_glass_on(w) ? .66 : glass ? .90 : 1);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, look_dark ? .5 : glass ? .12 : .17);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	return FALSE;
}

static void note_shape(GtkWidget *w, GdkRectangle *a, gpointer u)
{
	(void)u;
	/* Without the compositor: rounded by the window's shape. */
	if (!gdk_screen_is_composited(gtk_widget_get_screen(w)) && gtk_widget_get_window(w))
		cut(gtk_widget_get_window(w), a->width, a->height, 12);
	note_place();
}

static void note_action(GtkButton *b, gpointer u)
{
	guint id = GPOINTER_TO_UINT(u);
	Note *n = g_hash_table_lookup(notes, GUINT_TO_POINTER(id));
	const char *key = g_object_get_data(G_OBJECT(b), "g4-key");
	if (!n || !key)
		return;
	if (n->act)
		n->act(key, n->act_data);
	else
		note_emit("ActionInvoked", g_variant_new("(us)", id, key));
	if (!n->resident)
		note_closed(n, 2);
}

static gboolean note_clicked(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w;
	guint id = GPOINTER_TO_UINT(u);
	Note *n = g_hash_table_lookup(notes, GUINT_TO_POINTER(id));
	if (!n || e->type != GDK_BUTTON_PRESS)
		return TRUE;
	for (char **a = n->actions; a && a[0] && a[1]; a += 2)
		if (!strcmp(a[0], "default")) {
			if (n->act)
				n->act("default", n->act_data);
			else
				note_emit("ActionInvoked", g_variant_new("(us)", id, "default"));
			break;
		}
	note_closed(n, 2);
	return TRUE;
}

/* The pointer resting on a banner keeps it. */
static gboolean note_hover(GtkWidget *w, GdkEventCrossing *e, gpointer u)
{
	(void)w;
	Note *n = g_hash_table_lookup(notes, u);
	if (!n || e->detail == GDK_NOTIFY_INFERIOR || n->timeout <= 0)
		return FALSE;
	if (e->type == GDK_ENTER_NOTIFY && n->expire) {
		gint64 left = n->expire_at - g_get_monotonic_time();
		g_source_remove(n->expire);
		n->expire = 0;
		n->expire_at = MAX(left, 0);
	} else if (e->type == GDK_LEAVE_NOTIFY && !n->expire) {
		note_arm(n, MAX(1500, (int)(n->expire_at / 1000)));
	}
	return FALSE;
}

static GtkWidget *note_label(const char *text, const char *class, gboolean markup, int lines)
{
	GtkWidget *l = gtk_label_new(NULL);
	if (markup)
		gtk_label_set_markup(GTK_LABEL(l), text);
	else
		gtk_label_set_text(GTK_LABEL(l), text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), lines != 1);
	gtk_label_set_line_wrap_mode(GTK_LABEL(l), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_lines(GTK_LABEL(l), lines);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 1);
	gtk_style_context_add_class(gtk_widget_get_style_context(l), class);
	return l;
}

static void note_fill(Note *n)
{
	GtkWidget *w = n->banner, *old = gtk_bin_get_child(GTK_BIN(w));
	if (old)
		gtk_widget_destroy(old);
	GtkWidget *events = gtk_event_box_new();
	gtk_event_box_set_visible_window(GTK_EVENT_BOX(events), FALSE);
	g_signal_connect(events, "button-press-event", G_CALLBACK(note_clicked), GUINT_TO_POINTER(n->id));
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 11);
	gtk_container_set_border_width(GTK_CONTAINER(row), 11);
	g_autoptr(GdkPixbuf) pic = note_icon_pixbuf(n->icon, n->image, NOTE_ICON);
	GtkWidget *img = pic ? gtk_image_new_from_pixbuf(pic) : gtk_image_new();
	gtk_widget_set_valign(img, GTK_ALIGN_START);
	gtk_widget_set_size_request(img, NOTE_ICON, NOTE_ICON);
	gtk_box_pack_start(GTK_BOX(row), img, FALSE, FALSE, 0);
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
	gtk_widget_set_hexpand(col, TRUE);
	if (*n->app)
		gtk_box_pack_start(GTK_BOX(col), note_label(n->app, "g4-note-app", FALSE, 1), FALSE, FALSE, 0);
	if (*n->summary)
		gtk_box_pack_start(GTK_BOX(col), note_label(n->summary, "g4-note-title", FALSE, 2), FALSE, FALSE, 0);
	if (*n->body)
		gtk_box_pack_start(GTK_BOX(col), note_label(n->body, "g4-note-body", TRUE, 4), FALSE, FALSE, 0);
	n->bar = NULL;
	if (n->value >= 0) {
		n->bar = gtk_progress_bar_new();
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(n->bar), MIN(n->value, 100) / 100.0);
		gtk_box_pack_start(GTK_BOX(col), n->bar, FALSE, FALSE, 0);
	}
	/* The actions, as buttons along the bottom ("default" is the click itself). */
	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	int count = 0;
	for (char **a = n->actions; a && a[0] && a[1] && count < 3; a += 2) {
		if (!strcmp(a[0], "default") || !*a[1])
			continue;
		g_autofree char *label = note_cut(a[1], 24);
		GtkWidget *b = gtk_button_new_with_label(label);
		g_object_set_data_full(G_OBJECT(b), "g4-key", g_strdup(a[0]), g_free);
		g_signal_connect(b, "clicked", G_CALLBACK(note_action), GUINT_TO_POINTER(n->id));
		gtk_box_pack_start(GTK_BOX(buttons), b, FALSE, FALSE, 0);
		count++;
	}
	if (count) {
		gtk_widget_set_halign(buttons, GTK_ALIGN_END);
		gtk_widget_set_margin_top(buttons, 7);
		gtk_box_pack_start(GTK_BOX(col), buttons, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(events), row);
	gtk_container_add(GTK_CONTAINER(w), events);
	gtk_widget_show_all(events);
	gtk_window_resize(GTK_WINDOW(w), NOTE_W, 1);
}

static void note_banner(Note *n)
{
	/* Room: the oldest goes if there are four already. */
	int shown = 0;
	Note *oldest = NULL;
	for (GList *l = note_shown; l; l = l->next)
		if (!((Note *)l->data)->leaving) {
			shown++;
			oldest = l->data;
		}
	if (shown >= NOTE_MAX && oldest && oldest->id)
		note_closed(oldest, 1);

	GtkWidget *w = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_window_set_type_hint(GTK_WINDOW(w), GDK_WINDOW_TYPE_HINT_NOTIFICATION);
	gtk_style_context_add_class(gtk_widget_get_style_context(w), "g4-note");
	gtk_widget_set_app_paintable(w, TRUE);
	GdkScreen *s = gtk_widget_get_screen(w);
	if (gdk_screen_is_composited(s) && gdk_screen_get_rgba_visual(s))
		gtk_widget_set_visual(w, gdk_screen_get_rgba_visual(s));
	g4_glass_whole(w, 12);       /* (glass: the frosted desktop under all of it, corners of 12) */
	gtk_widget_set_size_request(w, NOTE_W, -1);
	gtk_widget_add_events(w, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
	g_signal_connect(w, "draw", G_CALLBACK(note_draw), NULL);
	g_signal_connect(w, "size-allocate", G_CALLBACK(note_shape), NULL);
	g_signal_connect(w, "enter-notify-event", G_CALLBACK(note_hover), GUINT_TO_POINTER(n->id));
	g_signal_connect(w, "leave-notify-event", G_CALLBACK(note_hover), GUINT_TO_POINTER(n->id));
	n->banner = w;
	note_fill(n);
	/* In from the right, at the top; the others move down to make room. */
	n->x = SW + 10;
	n->y = n->ty = BAR + NOTE_GAP;
	n->tx = SW - NOTE_W - 10;
	gtk_window_move(GTK_WINDOW(w), MX + n->x, MY + n->y);
	note_shown = g_list_prepend(note_shown, n);
	gtk_widget_show(w);
	note_place();
}

static void note_free(Note *n)
{
	g_free(n->app);
	g_free(n->summary);
	g_free(n->body);
	g_free(n->icon);
	if (n->image)
		g_object_unref(n->image);
	g_strfreev(n->actions);
	if (n->act_free)
		n->act_free(n->act_data);
	g_free(n);
}

static void note_closed(Note *n, guint reason)
{
	guint id = n->id;
	note_unbanner(n);
	g_hash_table_remove(notes, GUINT_TO_POINTER(id));
	note_emit("NotificationClosed", g_variant_new("(uu)", id, reason));
	note_free(n);
}

/* ---- The day's list ---- */

static void past_free(Past *p)
{
	g_free(p->app);
	g_free(p->summary);
	g_free(p->body);
	g_free(p->icon);
	if (p->image)
		g_object_unref(p->image);
	g_free(p);
}

/* Only today's: yesterday's go as the day changes. */
static void note_forget_old(void)
{
	g_autoptr(GDateTime) today = g_date_time_new_now_local();
	int d = g_date_time_get_day_of_year(today), y = g_date_time_get_year(today);
	while (note_past.length) {
		Past *p = g_queue_peek_tail(&note_past);
		g_autoptr(GDateTime) t = g_date_time_new_from_unix_local(p->when / G_USEC_PER_SEC);
		if (note_past.length <= NOTE_HISTORY && g_date_time_get_day_of_year(t) == d && g_date_time_get_year(t) == y)
			break;
		past_free(g_queue_pop_tail(&note_past));
	}
}

/* ---- The history file, for g4-today's Notifications tab ----
 * ~/.cache/g4linux/notifications.jsonl: a line of JSON per notification as it comes
 * (apps/today/notes.c reads it): id, time (seconds since 1970), app, icon (a theme icon's
 * name, or ""), summary (plain text) and body (the safe markup shown). Kept to the last
 * 100, and nothing older than yesterday (dropped at midnight): Today shows today's and
 * yesterday's. */
#define NOTE_FILE_MOST 100

static char *note_history_path(void) { return g_build_filename(g_get_user_cache_dir(), "g4linux", "notifications.jsonl", NULL); }

static void json_str(GString *o, const char *s)
{
	g_string_append_c(o, '"');
	for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_printf(o, "\\%c", *p);
		else if (*p < 0x20)
			g_string_append_printf(o, "\\u%04x", *p);
		else
			g_string_append_c(o, *p);
	}
	g_string_append_c(o, '"');
}

/* The start of yesterday, in seconds since 1970. */
static gint64 note_yesterday(void)
{
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autoptr(GDateTime) d = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
						       g_date_time_get_day_of_month(now), 0, 0, 0);
	g_autoptr(GDateTime) y = g_date_time_add_days(d, -1);
	return g_date_time_to_unix(y);
}

/* The file again, without what's older than yesterday, the most recent `keep` lines,
 * and `add` after them. A notification written again (replaced, with new words) takes
 * the place of its old line, so it isn't there twice. */
static void note_file_write(const char *add, int keep)
{
	g_autofree char *f = note_history_path(), *text = NULL, *dir = g_path_get_dirname(f);
	gint64 since = note_yesterday();
	const char *comma = add ? strchr(add, ',') : NULL;
	g_autofree char *same = comma ? g_strndup(add, comma - add + 1) : NULL;   /* {"id": N, */
	g_autoptr(GPtrArray) lines = g_ptr_array_new();
	g_auto(GStrv) old = NULL;
	if (g_file_get_contents(f, &text, NULL, NULL)) {
		old = g_strsplit(text, "\n", -1);
		for (char **l = old; *l; l++) {
			/* Every line is ours: it starts {"id": N, "time": T, ... */
			const char *t = strstr(*l, "\"time\": ");
			if (**l && t && g_ascii_strtoll(t + 8, NULL, 10) >= since && !(same && g_str_has_prefix(*l, same)))
				g_ptr_array_add(lines, *l);
		}
	}
	GString *out = g_string_new("");
	for (guint i = lines->len > (guint)keep ? lines->len - keep : 0; i < lines->len; i++)
		g_string_append_printf(out, "%s\n", (char *)lines->pdata[i]);
	if (add)
		g_string_append_printf(out, "%s\n", add);
	g_mkdir_with_parents(dir, 0700);
	g_file_set_contents_full(f, out->str, out->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
	g_string_free(out, TRUE);
}

static void note_file_add(Note *n)
{
	GString *o = g_string_new("");
	g_string_append_printf(o, "{\"id\": %u, \"time\": %" G_GINT64_FORMAT ", \"app\": ", n->id, n->when / G_USEC_PER_SEC);
	json_str(o, n->app);
	g_string_append(o, ", \"icon\": ");
	json_str(o, n->icon && !strchr(n->icon, '/') ? n->icon : "");
	g_string_append(o, ", \"summary\": ");
	json_str(o, n->summary);
	g_string_append(o, ", \"body\": ");
	json_str(o, n->body);
	g_string_append_c(o, '}');
	note_file_write(o->str, NOTE_FILE_MOST - 1);
	g_string_free(o, TRUE);
}

/* Numbers carry on from the history's after a restart: Today keeps the newest line for
 * each number, so a new notification 1 mustn't take the place of yesterday's 1. (Only
 * {"id": begins a line: quotes in the words are written \".) */
static void note_ids_carry_on(void)
{
	g_autofree char *f = note_history_path(), *text = NULL;
	if (!g_file_get_contents(f, &text, NULL, NULL))
		return;
	for (const char *p = text; (p = strstr(p, "{\"id\": ")); p++) {
		guint64 id = g_ascii_strtoull(p + 7, NULL, 10);
		if (id >= note_next_id && id < G_MAXUINT)
			note_next_id = (guint)id + 1;
	}
}

/* At midnight: the day before yesterday's go (and again each midnight). */
static gboolean note_midnight(gpointer u)
{
	(void)u;
	note_file_write(NULL, NOTE_FILE_MOST);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autoptr(GDateTime) d = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
						       g_date_time_get_day_of_month(now), 0, 0, 0);
	g_autoptr(GDateTime) next = g_date_time_add_days(d, 1);
	gint64 secs = g_date_time_to_unix(next) - g_date_time_to_unix(now);
	g_timeout_add_seconds((guint)CLAMP(secs + 2, 60, 86400 + 60), note_midnight, NULL);
	return G_SOURCE_REMOVE;
}

/* Do Not Disturb: g4-today's switch, ~/.config/g4linux/do-not-disturb, holding when it
 * ends (seconds since 1970). Banners wait until then; the history still has them. */
static gboolean note_dnd(void)
{
	g_autofree char *f = settings_file("do-not-disturb"), *t = NULL;
	return g_file_get_contents(f, &t, NULL, NULL) && g_ascii_strtoll(t, NULL, 10) > g_get_real_time() / G_USEC_PER_SEC;
}

static void note_remember(Note *n)
{
	note_file_add(n);
	for (GList *l = note_past.head; l; l = l->next) {
		Past *p = l->data;
		if (p->id == n->id) {   /* replaced: the list has the latest words */
			g_queue_delete_link(&note_past, l);
			past_free(p);
			break;
		}
	}
	Past *p = g_new0(Past, 1);
	p->id = n->id;
	p->app = g_strdup(n->app);
	p->summary = g_strdup(n->summary);
	p->body = g_strdup(n->body);
	p->icon = g_strdup(n->icon);
	p->image = n->image ? gdk_pixbuf_scale_simple(n->image, 24, 24, GDK_INTERP_BILINEAR) : NULL;
	p->when = n->when;
	g_queue_push_head(&note_past, p);
	note_forget_old();
	note_unread = TRUE;
	if (note_area)
		gtk_widget_queue_draw(note_area);
}

static void note_clear(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	while (note_past.length)
		past_free(g_queue_pop_head(&note_past));
	note_file_write(NULL, 0);        /* (and the history file, which is the same list) */
	gtk_widget_hide(note_pop);
	gtk_grab_remove(note_pop);
	gdk_seat_ungrab(gdk_display_get_default_seat(gdk_display_get_default()));
}

static void note_fill_list(void)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(note_list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	note_forget_old();
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	GtkWidget *title = gtk_label_new("Notifications");
	gtk_style_context_add_class(gtk_widget_get_style_context(title), "g4-note-head");
	gtk_box_pack_start(GTK_BOX(head), title, FALSE, FALSE, 0);
	if (note_past.length) {
		GtkWidget *clear = gtk_button_new_with_label("Clear");
		gtk_widget_set_valign(clear, GTK_ALIGN_CENTER);
		gtk_widget_set_margin_end(clear, 10);
		g_signal_connect(clear, "clicked", G_CALLBACK(note_clear), NULL);
		gtk_box_pack_end(GTK_BOX(head), clear, FALSE, FALSE, 0);
	}
	gtk_box_pack_start(GTK_BOX(note_list), head, FALSE, FALSE, 0);
	if (!note_past.length) {
		GtkWidget *none = gtk_label_new("No notifications today");
		gtk_style_context_add_class(gtk_widget_get_style_context(none), "g4-note-none");
		gtk_box_pack_start(GTK_BOX(note_list), none, FALSE, FALSE, 0);
		return;
	}
	GtkWidget *items = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	for (GList *l = note_past.head; l; l = l->next) {
		Past *p = l->data;
		GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
		gtk_style_context_add_class(gtk_widget_get_style_context(row), "g4-note-item");
		g_autoptr(GdkPixbuf) pic = note_icon_pixbuf(p->icon, p->image, 24);
		GtkWidget *img = pic ? gtk_image_new_from_pixbuf(pic) : gtk_image_new();
		gtk_widget_set_valign(img, GTK_ALIGN_START);
		gtk_box_pack_start(GTK_BOX(row), img, FALSE, FALSE, 0);
		GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
		g_autoptr(GDateTime) t = g_date_time_new_from_unix_local(p->when / G_USEC_PER_SEC);
		g_autofree char *at = g_date_time_format(t, "%-I:%M %p");
		g_autofree char *line = g_strdup_printf("%s%s%s", p->app, *p->app ? "  ·  " : "", at);
		gtk_box_pack_start(GTK_BOX(col), note_label(line, "g4-note-app", FALSE, 1), FALSE, FALSE, 0);
		if (*p->summary)
			gtk_box_pack_start(GTK_BOX(col), note_label(p->summary, "g4-note-title", FALSE, 2), FALSE, FALSE, 0);
		if (*p->body)
			gtk_box_pack_start(GTK_BOX(col), note_label(p->body, "g4-note-body", TRUE, 3), FALSE, FALSE, 0);
		gtk_widget_set_hexpand(col, TRUE);
		gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);
		gtk_box_pack_start(GTK_BOX(items), row, FALSE, FALSE, 0);
	}
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), MIN(460, SH - 120));
	gtk_container_add(GTK_CONTAINER(scroll), items);
	gtk_box_pack_start(GTK_BOX(note_list), scroll, FALSE, FALSE, 0);
}

/* Today didn't answer on the bus (not running yet): started, to open. */
static void note_today_done(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autoptr(GError) err = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &err);
	if (err)
		run("exec g4-today --toggle");
}

static gboolean note_on_bar(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)e; (void)u;
	/* G4 Linux 27: Notification Center's Today panel, when it's installed (apps/today).
	 * Asked over the bus (g4-session keeps it running): starting it costs a G4 a
	 * quarter of a second. */
	g_autofree char *today = g_find_program_in_path("g4-today");
	if (today) {
		if (note_bus)
			g_dbus_connection_call(note_bus, "org.g4linux.Today", "/org/g4linux/Today", "org.freedesktop.Application",
					       "ActivateAction", g_variant_new("(sava{sv})", "toggle", NULL, NULL), NULL,
					       G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000, NULL, note_today_done, NULL);
		else
			run("exec g4-today --toggle");
		note_unread = FALSE;
		gtk_widget_queue_draw(note_area);
		return TRUE;
	}
	if (!note_pop) {
		note_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
		gtk_widget_set_size_request(note_list, 320, -1);
		gtk_style_context_add_class(gtk_widget_get_style_context(note_list), "g4-notes");
		note_pop = pop_new(note_list);
	}
	note_fill_list();
	gtk_widget_show_all(note_list);
	note_unread = FALSE;
	gtk_widget_queue_draw(note_area);
	/* Its natural size: the list's, up to the scroller's limit. */
	GtkRequisition nat;
	gtk_widget_get_preferred_size(note_pop, NULL, &nat);
	gtk_window_resize(GTK_WINDOW(note_pop), nat.width, nat.height);
	pop_show(note_pop, middle_of(w));
	return TRUE;
}

/* The menu bar's icon: the list, as Mac OS X drew Notification Center's; a blue dot
 * when there's something new since it was last opened. */
static gboolean note_draw_icon(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	/* Catalina's: three lines with a dot before each, 18 across (from the item's left:
	 * the menu bar's items are evenly spaced by their drawings' own widths). */
	double h = gtk_widget_get_allocated_height(w), x = 0, y = floor(h / 2) - 5;
	gboolean dark = gtk_style_context_has_class(gtk_widget_get_style_context(bar), "dark");
	double c = dark ? 1 : 0;
	cairo_set_source_rgba(cr, c, c, c, .85);
	for (int i = 0; i < 3; i++) {   /* (the lines on whole pixels, 4 apart, as the Mac's) */
		cairo_arc(cr, x + 1.5, y + i * 4 + 1, 1.5, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_rectangle(cr, x + 5, y + i * 4, 13, 2);
		cairo_fill(cr);
	}
	if (note_unread) {
		cairo_arc(cr, x + 18, y - 1.5, 2.6, 0, 2 * G_PI);
		set_accent(cr, 1);
		cairo_fill(cr);
	}
	return FALSE;
}

/* ---- The service ---- */

static guint note_new(const char *app, guint replaces, const char *app_icon, const char *summary, const char *body,
		      char **actions, GVariant *hints, int timeout)
{
	Note *n = replaces ? g_hash_table_lookup(notes, GUINT_TO_POINTER(replaces)) : NULL;
	/* What it said before: an update that changes only its progress moves only its bar. */
	g_autofree char *was_summary = n ? g_strdup(n->summary) : NULL, *was_body = n ? g_strdup(n->body) : NULL;
	g_autofree char *was_icon = n ? g_strdup(n->icon) : NULL;
	gboolean was_image = n && n->image, was_bar = n && n->value >= 0;
	if (n) {
		g_free(n->app); g_free(n->summary); g_free(n->body); g_free(n->icon);
		if (n->image) g_object_unref(n->image);
		g_strfreev(n->actions);
		n->icon = NULL;
		n->image = NULL;
	} else {
		/* At most 200 open: ones that never expire can't pile up for ever. */
		if (g_hash_table_size(notes) >= NOTE_OPEN) {
			GHashTableIter hi;
			gpointer k, val;
			Note *oldest = NULL;
			g_hash_table_iter_init(&hi, notes);
			while (g_hash_table_iter_next(&hi, &k, &val))
				if (!oldest || ((Note *)val)->when < oldest->when)
					oldest = val;
			if (oldest)
				note_closed(oldest, 1);
		}
		n = g_new0(Note, 1);
		n->id = note_next_id++;
		if (!note_next_id)
			note_next_id = 1;
		g_hash_table_insert(notes, GUINT_TO_POINTER(n->id), n);
	}
	n->app = note_cut(app, 48);
	n->summary = note_cut(summary, 160);
	g_autofree char *cut = note_cut(body, 1200);
	n->body = note_markup(cut);
	guint count = actions ? g_strv_length(actions) : 0;
	n->actions = g_new0(char *, MIN(count, 16) + 1);
	for (guint i = 0; i < count && i < 16; i++)
		n->actions[i] = note_cut(actions[i], 64);
	n->when = g_get_real_time();
	n->value = -1;

	guchar urgency = 1;
	const char *path = NULL, *entry = NULL;
	GVariant *data = NULL;
	GVariantIter it;
	const char *key;
	GVariant *v;
	g_variant_iter_init(&it, hints);
	while (g_variant_iter_next(&it, "{&sv}", &key, &v)) {
		if (!strcmp(key, "urgency") && g_variant_is_of_type(v, G_VARIANT_TYPE_BYTE))
			urgency = g_variant_get_byte(v);
		else if (!strcmp(key, "transient") && g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN))
			n->transient = g_variant_get_boolean(v);
		else if (!strcmp(key, "resident") && g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN))
			n->resident = g_variant_get_boolean(v);
		else if ((!strcmp(key, "image-data") || !strcmp(key, "image_data") || (!strcmp(key, "icon_data") && !data)) &&
			 g_variant_is_of_type(v, G_VARIANT_TYPE("(iiibiiay)"))) {
			if (data) g_variant_unref(data);
			data = g_variant_ref(v);
		} else if ((!strcmp(key, "image-path") || !strcmp(key, "image_path")) && g_variant_is_of_type(v, G_VARIANT_TYPE_STRING))
			path = g_variant_get_string(v, NULL);
		else if (!strcmp(key, "desktop-entry") && g_variant_is_of_type(v, G_VARIANT_TYPE_STRING))
			entry = g_variant_get_string(v, NULL);
		else if (!strcmp(key, "value")) {
			/* Progress: an int by the specification; some send other numbers. */
			gint64 val = g_variant_is_of_type(v, G_VARIANT_TYPE_INT32) ? g_variant_get_int32(v)
				: g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32) ? (gint64)g_variant_get_uint32(v)
				: g_variant_is_of_type(v, G_VARIANT_TYPE_BYTE) ? g_variant_get_byte(v)
				: g_variant_is_of_type(v, G_VARIANT_TYPE_DOUBLE) ? (gint64)g_variant_get_double(v) : -1;
			n->value = val < 0 ? -1 : (int)MIN(val, 100);
		}
		g_variant_unref(v);
	}
	/* The picture, in the order the specification gives: image-data, image-path, the
	 * program's icon (a file or a theme icon), its desktop entry's icon. */
	if (data) {
		n->image = note_image_data(data);
		g_variant_unref(data);
	}
	if (!n->image && path && *path)
		n->image = path[0] == '/' || g_str_has_prefix(path, "file://") ? note_file(path) : NULL;
	if (!n->image && path && *path && path[0] != '/' && !strstr(path, "://"))
		n->icon = note_cut(path, 128);
	if (!n->image && !n->icon && app_icon && *app_icon) {
		if (app_icon[0] == '/' || g_str_has_prefix(app_icon, "file://"))
			n->image = note_file(app_icon);
		else
			n->icon = note_cut(app_icon, 128);
	}
	if (!n->image && !n->icon) {
		n->icon = note_desktop_icon(entry);
		if (n->icon && n->icon[0] == '/') {
			n->image = note_file(n->icon);
			g_clear_pointer(&n->icon, g_free);
		}
	}

	n->timeout = urgency >= 2 ? 0 : timeout < 0 ? 5000 : timeout == 0 ? 0 : CLAMP(timeout, 1500, 120000);
	gboolean running = n->value >= 0 && n->value < 100;
	if (running)
		n->timeout = 0;              /* up while its progress runs */
	/* (The history has what it ends as, not each step of its progress.) */
	if (!n->transient && !running)
		note_remember(n);

	/* A banner, unless the screen is locked, or programs are sending a flood of new
	 * ones (a banner that's up takes its updates, a download's progress, say). */
	if (n->banner && was_bar && n->value >= 0 && n->bar && !g_strcmp0(was_summary, n->summary) &&
	    !g_strcmp0(was_body, n->body) && !g_strcmp0(was_icon, n->icon) && was_image == (n->image != NULL)) {
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(n->bar), n->value / 100.0);   /* only the bar */
	} else if (n->banner) {
		note_fill(n);
	} else {
		gint64 now = g_get_monotonic_time();
		if (now - note_burst_start > 10 * G_USEC_PER_SEC) {
			note_burst_start = now;
			note_burst = 0;
		}
		gboolean flood = ++note_burst > 30;
		if (!note_hidden && !flood && !note_screen_locked() && !note_dnd())
			note_banner(n);
	}
	note_arm(n, n->timeout);
	return n->id;
}

/* ---- g4-shell's own notifications ---- */

/* A notification from g4-shell itself: as a program's, with a picture of its own, actions
 * (key, label, ... NULL; "default" is a click on it) answered by act(key, data), and
 * progress (0-100, or -1). replaces: the one it takes the place of (0: a new one). */
static guint note_send(guint replaces, const char *app, const char *summary, const char *body, GdkPixbuf *image,
		       const char *const *actions, int value, int timeout,
		       void (*act)(const char *, gpointer), gpointer data, GDestroyNotify data_free)
{
	GVariantBuilder hints;
	g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
	if (value >= 0)
		g_variant_builder_add(&hints, "{sv}", "value", g_variant_new_int32(value));
	Note *old = replaces ? g_hash_table_lookup(notes, GUINT_TO_POINTER(replaces)) : NULL;
	if (old && old->act_free) {
		old->act_free(old->act_data);        /* (the new one's take their place) */
		old->act_free = NULL;
	}
	if (old)
		old->act = NULL;
	GVariant *h = g_variant_ref_sink(g_variant_builder_end(&hints));
	guint id = note_new(app, replaces, "", summary, body, (char **)actions, h, timeout);
	g_variant_unref(h);
	Note *n = g_hash_table_lookup(notes, GUINT_TO_POINTER(id));
	if (n) {
		n->act = act;
		n->act_data = data;
		n->act_free = data_free;
		if (image && n->image != image) {
			if (n->image)
				g_object_unref(n->image);
			n->image = g_object_ref(image);
			if (n->banner)
				note_fill(n);
			/* (The history's line has no picture: it names a theme icon or none.) */
		}
	} else if (data_free)
		data_free(data);
	return id;
}

/* Its progress moved: only the bar changes. */
static void note_progress(guint id, int value)
{
	Note *n = g_hash_table_lookup(notes, GUINT_TO_POINTER(id));
	if (!n)
		return;
	n->value = CLAMP(value, 0, 100);
	if (n->bar)
		gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(n->bar), n->value / 100.0);
}

static void note_call(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
		      GVariant *args, GDBusMethodInvocation *inv, gpointer u)
{
	(void)c; (void)sender; (void)path; (void)iface; (void)u;
	if (!strcmp(method, "GetCapabilities")) {
		const char *caps[] = {"actions", "body", "body-markup", "icon-static", "persistence", NULL};
		g_dbus_method_invocation_return_value(inv, g_variant_new("(^as)", caps));
	} else if (!strcmp(method, "GetServerInformation")) {
		g_dbus_method_invocation_return_value(inv, g_variant_new("(ssss)", "G4 Linux", "G4 Linux", "27", "1.2"));
	} else if (!strcmp(method, "Notify")) {
		const char *app, *icon, *summary, *body;
		guint replaces;
		gint timeout;
		g_autofree const char **actions = NULL;
		g_autoptr(GVariant) hints = NULL;
		g_variant_get(args, "(&su&s&s&s^a&s@a{sv}i)", &app, &replaces, &icon, &summary, &body, &actions, &hints, &timeout);
		guint id = note_new(app, replaces, icon, summary, body, (char **)actions, hints, timeout);
		g_dbus_method_invocation_return_value(inv, g_variant_new("(u)", id));
	} else if (!strcmp(method, "CloseNotification")) {
		guint id;
		g_variant_get(args, "(u)", &id);
		Note *n = g_hash_table_lookup(notes, GUINT_TO_POINTER(id));
		if (n)
			note_closed(n, 3);
		g_dbus_method_invocation_return_value(inv, NULL);
	} else {
		g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "No such method");
	}
}

static void note_bus_acquired(GDBusConnection *c, const char *name, gpointer u)
{
	(void)name; (void)u;
	static const GDBusInterfaceVTable vt = {note_call, NULL, NULL, {0}};
	g_autoptr(GDBusNodeInfo) info = g_dbus_node_info_new_for_xml(NOTE_XML, NULL);
	g_autoptr(GError) err = NULL;
	if (!g_dbus_connection_register_object(c, "/org/freedesktop/Notifications", info->interfaces[0], &vt, NULL, NULL, &err))
		g_printerr("g4-shell: notifications: %s\n", err->message);
	note_bus = c;
}

static void note_name_lost(GDBusConnection *c, const char *name, gpointer u)
{
	(void)u;
	g_printerr("g4-shell: notifications: %s %s\n", name, c ? "is another program's" : "can't be had: no session bus");
}

/* The lock screen's state changing: banners go, and menus close, when it locks. */
static GdkFilterReturn note_root_event(GdkXEvent *x, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	XEvent *ev = (XEvent *)x;
	if (ev->type != PropertyNotify || ev->xproperty.atom != atom("_G4_LOCK_STATE"))
		return GDK_FILTER_CONTINUE;
	gboolean locked = note_screen_locked();
	if (locked) {
		note_close_menus();
		for (GList *l = note_shown; l; l = l->next) {
			Note *n = l->data;
			if (!n->leaving && n->banner) {
				gtk_widget_hide(n->banner);
				gtk_widget_destroy(n->banner);
				n->banner = NULL;
			}
		}
		/* (Their notes stay open until they expire: they're in the list.) */
		GList *keep = NULL;
		for (GList *l = note_shown; l; l = l->next)
			if (((Note *)l->data)->leaving)
				keep = g_list_append(keep, l->data);
		g_list_free(note_shown);
		note_shown = keep;
	}
	note_hidden = locked;
	return GDK_FILTER_CONTINUE;
}

/* The menu bar's item, at its right-hand end, and the service started. */
static void notify_bar_item(GtkWidget *menubar)
{
	notes = g_hash_table_new(g_direct_hash, g_direct_equal);
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, NOTE_CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	note_area = drawing(21, G_CALLBACK(note_draw_icon));
	GtkWidget *item = bar_item(menubar, note_area, NULL);
	g_signal_connect(item, "button-press-event", G_CALLBACK(note_on_bar), NULL);

	GdkWindow *rw = gdk_screen_get_root_window(gdk_screen_get_default());
	gdk_window_set_events(rw, gdk_window_get_events(rw) | GDK_PROPERTY_CHANGE_MASK);
	gdk_window_add_filter(rw, note_root_event, NULL);
	note_hidden = note_screen_locked();
	note_ids_carry_on();
	note_midnight(NULL);             /* tidy the history now, and at each midnight */

	g_bus_own_name(G_BUS_TYPE_SESSION, "org.freedesktop.Notifications", G_BUS_NAME_OWNER_FLAGS_REPLACE,
		       note_bus_acquired, NULL, note_name_lost, NULL, NULL);
}
