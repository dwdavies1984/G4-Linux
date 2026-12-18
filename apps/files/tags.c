/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tags: Catalina's seven colours, kept where other Linux programs look for tags: the
 * user.xdg.tags extended attribute, the names separated by commas ("Red,Work"). Tags
 * of other names are kept as they are and shown as a hollow dot. A disk with no room
 * for extended attributes (FAT, say) simply has no tags: ops.c says so if asked.
 *
 * GIO reads the attribute as "xattr::xdg.tags" with any byte outside printable ASCII
 * (and the backslash) written \xNN, and writes it back the same way.
 *
 * Here: the names and colours, the dots drawn beside names in every view, the context
 * menu's row of colours, the Tags popover (the toolbar's Tags button, "Add Tags…") and
 * the row of colours in Get Info and the preview pane.
 */
#include "files.h"
#include <math.h>
#include <string.h>

const char *const tag_names[N_TAGS] = {"Red", "Orange", "Yellow", "Green", "Blue", "Purple", "Grey"};
const guint32 tag_colours[N_TAGS] = {0xfc605c, 0xf7a43b, 0xf5cf3e, 0x5bc44c, 0x3d8ef5, 0xb36fd6, 0x9b9ba0};

int tag_index(const char *name)
{
	if (!name)
		return -1;
	for (int i = 0; i < N_TAGS; i++)
		if (!g_ascii_strcasecmp(name, tag_names[i]))
			return i;
	if (!g_ascii_strcasecmp(name, "Gray"))   /* as a Mac or another program may spell it */
		return 6;
	return -1;
}

/* ---- The attribute's value ---- */

static char *unescape(const char *s)
{
	GString *o = g_string_new(NULL);
	for (; *s; s++) {
		if (s[0] == '\\' && s[1] == 'x' && g_ascii_isxdigit(s[2]) && g_ascii_isxdigit(s[3])) {
			g_string_append_c(o, (char)(g_ascii_xdigit_value(s[2]) * 16 + g_ascii_xdigit_value(s[3])));
			s += 3;
		} else
			g_string_append_c(o, *s);
	}
	return g_string_free(o, FALSE);
}

char **tags_split(const char *escaped)
{
	GPtrArray *a = g_ptr_array_new();
	if (escaped && *escaped) {
		char *raw = unescape(escaped);
		char **parts = g_strsplit(raw, ",", -1);
		for (char **p = parts; *p; p++) {
			char *t = g_strstrip(*p);
			if (*t && g_utf8_validate(t, -1, NULL))
				g_ptr_array_add(a, g_strdup(t));
		}
		g_strfreev(parts);
		g_free(raw);
	}
	g_ptr_array_add(a, NULL);
	return (char **)g_ptr_array_free(a, FALSE);
}

char *tags_join(char **names)
{
	GString *o = g_string_new(NULL);
	for (char **n = names; n && *n; n++) {
		if (o->len)
			g_string_append_c(o, ',');
		for (const guchar *c = (const guchar *)*n; *c; c++) {
			if (*c < 32 || *c > 126 || *c == '\\')
				g_string_append_printf(o, "\\x%02x", *c);
			else
				g_string_append_c(o, (char)*c);
		}
	}
	return g_string_free(o, FALSE);
}

guint8 tags_from_string(const char *escaped)
{
	if (!escaped || !*escaped)
		return 0;
	/* The usual case, a colour name or two in plain ASCII, without making copies. */
	guint8 m = 0;
	const char *s = escaped;
	while (*s) {
		while (*s == ' ' || *s == ',')
			s++;
		const char *e = s;
		while (*e && *e != ',')
			e++;
		const char *t = e;
		while (t > s && t[-1] == ' ')
			t--;
		if (t > s) {
			char word[16];
			int n = (int)(t - s), k = -1;
			if (n < (int)sizeof word) {
				memcpy(word, s, n);
				word[n] = 0;
				k = tag_index(word);
			}
			m |= k >= 0 ? (guint8)(1 << k) : TAG_OTHER;
		}
		s = e;
	}
	return m;
}

guint8 tags_of_info(GFileInfo *i)
{
	if (!i || !g_file_info_has_attribute(i, TAGS_ATTR))
		return 0;
	return tags_from_string(g_file_info_get_attribute_string(i, TAGS_ATTR));
}

/* ---- Dots ---- */

static int count_dots(guint8 tags)
{
	int n = 0;
	for (int i = 0; i < 8; i++)
		n += (tags >> i) & 1;
	return n;
}

double tags_dots_width(guint8 tags, double r)
{
	int n = count_dots(tags);
	return n ? 2 * r + (n - 1) * r * 1.15 + 2 : 0;
}

/* Overlapping dots, as Catalina draws several tags: each ringed in the colour behind
 * it, so where they overlap they stay apart. */
void tags_draw_dots(cairo_t *cr, guint8 tags, double x, double cy, double r, guint32 ring)
{
	double cx = x + r + 1;
	cairo_save(cr);
	for (int i = 0; i < 8; i++) {
		if (!(tags & (1 << i)))
			continue;
		cairo_new_path(cr);
		cairo_arc(cr, cx, cy, r + 1, 0, 2 * G_PI);
		set_rgb(cr, ring, 1);
		cairo_fill(cr);
		if (i < N_TAGS) {
			cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
			set_rgb(cr, tag_colours[i], 1);
			cairo_fill(cr);
		} else {
			cairo_arc(cr, cx, cy, r - .6, 0, 2 * G_PI);
			set_rgb(cr, 0x8e8e93, 1);
			cairo_set_line_width(cr, 1.2);
			cairo_stroke(cr);
		}
		cx += r * 1.15;
	}
	cairo_restore(cr);
}

GdkPixbuf *tags_dots_pixbuf(guint8 tags)
{
	static GdkPixbuf *cache[256];
	if (!tags)
		return NULL;
	if (cache[tags])
		return cache[tags];
	double r = 4.5;
	int w = (int)ceil(tags_dots_width(tags, r)) + 4, h = 14;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	cairo_t *cr = cairo_create(s);
	tags_draw_dots(cr, tags, 2, h / 2.0, r, 0xffffff);
	cairo_destroy(cr);
	cache[tags] = gdk_pixbuf_get_from_surface(s, 0, 0, w, h);
	cairo_surface_destroy(s);
	return cache[tags];
}

/* ---- Which tags a set of files has ---- */

/* For each colour: 0 none of them has it, 1 some do, 2 all do. */
static void tag_state(GList *files, int state[N_TAGS])
{
	int have[N_TAGS] = {0}, n = 0;
	for (GList *l = files; l; l = l->next, n++) {
		GFileInfo *i = g_file_query_info(l->data, TAGS_ATTR, 0, NULL, NULL);
		guint8 m = tags_of_info(i);
		g_clear_object(&i);
		for (int k = 0; k < N_TAGS; k++)
			have[k] += (m >> k) & 1;
	}
	for (int k = 0; k < N_TAGS; k++)
		state[k] = !have[k] ? 0 : have[k] == n ? 2 : 1;
}

/* Clicking a colour: if every one has it, it comes off them all; otherwise all get it. */
static void toggle(Win *w, GList *files, int tag)
{
	int state[N_TAGS];
	tag_state(files, state);
	ops_set_tag(GTK_WINDOW(w->window), files, tag, state[tag] != 2);
}

/* ---- The context menu's row of colours ---- */

typedef struct {
	Win *w;
	GtkWidget *area;
	int state[N_TAGS];
	int hover;
	int slot[N_TAGS], n;   /* the colours shown, in order: those Preferences > Tags puts in menus */
} DotsItem;

#define DOT_PITCH 22
#define DOT_LEFT 14

static int dot_at(DotsItem *d)
{
	GdkWindow *win = gtk_widget_get_window(d->area);
	GdkSeat *seat = gdk_display_get_default_seat(gtk_widget_get_display(d->area));
	if (!win || !seat)
		return -1;
	int x, y;
	gdk_window_get_device_position(win, gdk_seat_get_pointer(seat), &x, &y, NULL);
	GtkAllocation a;
	gtk_widget_get_allocation(d->area, &a);
	if (!gtk_widget_get_has_window(d->area)) {   /* drawn in its parent's window */
		x -= a.x;
		y -= a.y;
	}
	if (y < 0 || y > a.height || x < DOT_LEFT - 4)
		return -1;
	int k = (x - DOT_LEFT + 4) / DOT_PITCH;
	return k < d->n ? d->slot[k] : -1;
}

static gboolean dots_draw(GtkWidget *a, cairo_t *cr, DotsItem *d)
{
	double cy = gtk_widget_get_allocated_height(a) / 2.0;
	for (int k = 0; k < d->n; k++) {
		int i = d->slot[k];
		double cx = DOT_LEFT + k * DOT_PITCH + 7;
		gboolean hover = i == d->hover;
		cairo_arc(cr, cx, cy, hover ? 8 : 7, 0, 2 * G_PI);
		set_rgb(cr, tag_colours[i], 1);
		cairo_fill(cr);
		if (d->state[i] || hover) {
			/* A tick on the colours they all have, a dash on those only some have;
			 * under the pointer, what a click does: × takes it off, + puts it on. */
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_set_line_width(cr, 1.8);
			cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
			if (hover && d->state[i] == 2) {
				cairo_move_to(cr, cx - 3, cy - 3);
				cairo_line_to(cr, cx + 3, cy + 3);
				cairo_move_to(cr, cx + 3, cy - 3);
				cairo_line_to(cr, cx - 3, cy + 3);
			} else if (hover) {
				cairo_move_to(cr, cx - 3.5, cy);
				cairo_line_to(cr, cx + 3.5, cy);
				cairo_move_to(cr, cx, cy - 3.5);
				cairo_line_to(cr, cx, cy + 3.5);
			} else if (d->state[i] == 2) {
				cairo_move_to(cr, cx - 3.5, cy);
				cairo_line_to(cr, cx - 1, cy + 2.8);
				cairo_line_to(cr, cx + 3.5, cy - 2.8);
			} else {
				cairo_move_to(cr, cx - 3, cy);
				cairo_line_to(cr, cx + 3, cy);
			}
			cairo_stroke(cr);
		}
	}
	return TRUE;
}

static gboolean dots_motion(GtkWidget *menu, GdkEvent *e, GtkWidget *item)
{
	(void)menu;
	(void)e;
	DotsItem *d = g_object_get_data(G_OBJECT(item), "dots");
	int h = d ? dot_at(d) : -1;
	if (d && h != d->hover) {
		d->hover = h;
		gtk_widget_queue_draw(d->area);
	}
	return FALSE;
}

static void dots_activate(GtkMenuItem *mi, DotsItem *d)
{
	(void)mi;
	int i = dot_at(d);
	if (i < 0)
		return;
	GList *files = win_selected_files(d->w);
	if (files)
		toggle(d->w, files, i);
	g_list_free_full(files, g_object_unref);
}

/* The menu's own window has the pointer's moves; the item follows them to light the
 * colour under it (and lets go when it goes). */
static void dots_parent_set(GtkWidget *item, GtkWidget *old, gpointer u)
{
	(void)old;
	(void)u;
	GtkWidget *menu = gtk_widget_get_parent(item);
	if (menu)
		g_signal_connect_object(menu, "motion-notify-event", G_CALLBACK(dots_motion), item, 0);
}

GtkWidget *tags_menu_item(Win *w)
{
	DotsItem *d = g_new0(DotsItem, 1);
	d->w = w;
	d->hover = -1;
	for (int t = 0; t < N_TAGS; t++)
		if (prefs.tags_menu & (1 << t))
			d->slot[d->n++] = t;
	GList *files = win_selected_files(w);
	tag_state(files, d->state);
	g_list_free_full(files, g_object_unref);
	GtkWidget *mi = gtk_menu_item_new();
	d->area = gtk_drawing_area_new();
	gtk_widget_set_size_request(d->area, DOT_LEFT + MAX(d->n, 1) * DOT_PITCH, 22);
	g_signal_connect(d->area, "draw", G_CALLBACK(dots_draw), d);
	gtk_container_add(GTK_CONTAINER(mi), d->area);
	g_signal_connect(mi, "activate", G_CALLBACK(dots_activate), d);
	g_signal_connect(mi, "parent-set", G_CALLBACK(dots_parent_set), NULL);
	g_object_set_data_full(G_OBJECT(mi), "dots", d, g_free);
	GString *tip = g_string_new(NULL);
	for (int k = 0; k < d->n; k++)
		g_string_append_printf(tip, "%s%s", k ? ", " : "", tag_names[d->slot[k]]);
	gtk_widget_set_tooltip_text(mi, tip->str);
	g_string_free(tip, TRUE);
	return mi;
}

/* ---- The Tags popover: a row a colour, ticked when the chosen items have it ---- */

typedef struct {
	Win *w;
	GList *files;   /* GFile, owned */
	GtkWidget *checks[N_TAGS];
	gboolean setting;
} Pop;

static void pop_free(gpointer p)
{
	Pop *t = p;
	g_list_free_full(t->files, g_object_unref);
	g_free(t);
}

static void pop_sync(Pop *t)
{
	int state[N_TAGS];
	tag_state(t->files, state);
	t->setting = TRUE;
	for (int i = 0; i < N_TAGS; i++) {
		gtk_toggle_button_set_inconsistent(GTK_TOGGLE_BUTTON(t->checks[i]), state[i] == 1);
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(t->checks[i]), state[i] == 2);
	}
	t->setting = FALSE;
}

static void pop_toggled(GtkToggleButton *b, Pop *t)
{
	if (t->setting)
		return;
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "tag"));
	gboolean was_some = gtk_toggle_button_get_inconsistent(b);
	ops_set_tag(GTK_WINDOW(t->w->window), t->files, i, was_some || gtk_toggle_button_get_active(b));
	pop_sync(t);
}

static gboolean dot_glyph_draw(GtkWidget *a, cairo_t *cr, gpointer p)
{
	int i = GPOINTER_TO_INT(p);
	double h = gtk_widget_get_allocated_height(a);
	tags_draw_dots(cr, (guint8)(1 << i), 1, h / 2, 5.5, 0xffffff);
	return TRUE;
}

static GtkWidget *dot_widget(int i)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, 15, 15);
	gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
	g_signal_connect(d, "draw", G_CALLBACK(dot_glyph_draw), GINT_TO_POINTER(i));
	return d;
}

void tags_popover(GtkWidget *relative_to, Win *w, GList *files)
{
	if (!files)
		return;
	Pop *t = g_new0(Pop, 1);
	t->w = w;
	for (GList *l = files; l; l = l->next)
		t->files = g_list_append(t->files, g_object_ref(l->data));
	GtkWidget *pop = gtk_popover_new(relative_to);
	add_class(pop, "tags-pop");
	g_object_set_data_full(G_OBJECT(pop), "tags", t, pop_free);
	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_container_set_border_width(GTK_CONTAINER(v), 8);
	int n = g_list_length(files);
	char *head = n == 1 ? g_strdup("Tags") : g_strdup_printf("Tags for %d items", n);
	GtkWidget *hl = label_new(head, "pop-title", 0);
	g_free(head);
	gtk_box_pack_start(GTK_BOX(v), hl, FALSE, FALSE, 2);
	for (int i = 0; i < N_TAGS; i++) {
		GtkWidget *c = gtk_check_button_new();
		GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
		gtk_box_pack_start(GTK_BOX(h), dot_widget(i), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(h), label_new(tag_names[i], NULL, 0), FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(c), h);
		g_object_set_data(G_OBJECT(c), "tag", GINT_TO_POINTER(i));
		g_signal_connect(c, "toggled", G_CALLBACK(pop_toggled), t);
		gtk_widget_set_focus_on_click(c, FALSE);
		t->checks[i] = c;
		gtk_box_pack_start(GTK_BOX(v), c, FALSE, FALSE, 0);
	}
	pop_sync(t);
	gtk_container_add(GTK_CONTAINER(pop), v);
	g_signal_connect(pop, "closed", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_widget_show_all(v);
	gtk_popover_popup(GTK_POPOVER(pop));
}

/* ---- Get Info's and the preview pane's row: a dot a colour, full when it has it ---- */

typedef struct {
	Win *w;
	GList *files;
	GtkWidget *btn[N_TAGS];
	int state[N_TAGS];
} Row;

static void row_free(gpointer p)
{
	Row *r = p;
	g_list_free_full(r->files, g_object_unref);
	g_free(r);
}

static gboolean row_dot_draw(GtkWidget *a, cairo_t *cr, Row *r)
{
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(a), "tag"));
	double W = gtk_widget_get_allocated_width(a), H = gtk_widget_get_allocated_height(a), cx = W / 2, cy = H / 2;
	gboolean on = r->state[i] == 2, some = r->state[i] == 1;
	GtkStateFlags sf = gtk_widget_get_state_flags(a);
	gboolean hover = (sf & GTK_STATE_FLAG_PRELIGHT) != 0;
	cairo_arc(cr, cx, cy, on || hover ? 7 : 6, 0, 2 * G_PI);
	if (on || some) {
		set_rgb(cr, tag_colours[i], on ? 1 : .55);
		cairo_fill(cr);
	} else {
		set_rgb(cr, tag_colours[i], hover ? .5 : .22);
		cairo_fill_preserve(cr);
		set_rgb(cr, tag_colours[i], .9);
		cairo_set_line_width(cr, 1.2);
		cairo_stroke(cr);
	}
	return TRUE;
}

static void row_sync(Row *r)
{
	tag_state(r->files, r->state);
	for (int i = 0; i < N_TAGS; i++) {
		char *tip = g_strdup_printf(r->state[i] == 2 ? "%s: click to take it off" : "%s: click to add it", tag_names[i]);
		gtk_widget_set_tooltip_text(r->btn[i], tip);
		g_free(tip);
		gtk_widget_queue_draw(r->btn[i]);
	}
}

static gboolean row_click(GtkWidget *a, GdkEventButton *e, Row *r)
{
	if (e->type != GDK_BUTTON_PRESS || e->button != 1)
		return FALSE;
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(a), "tag"));
	ops_set_tag(GTK_WINDOW(gtk_widget_get_toplevel(a)), r->files, i, r->state[i] != 2);
	row_sync(r);
	return TRUE;
}

static gboolean row_cross(GtkWidget *a, GdkEventCrossing *e, Row *r)
{
	(void)e;
	(void)r;
	gtk_widget_queue_draw(a);
	return FALSE;
}

GtkWidget *tags_editor(Win *w, GList *files)
{
	Row *r = g_new0(Row, 1);
	r->w = w;
	for (GList *l = files; l; l = l->next)
		r->files = g_list_append(r->files, g_object_ref(l->data));
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	add_class(h, "tag-row");
	g_object_set_data_full(G_OBJECT(h), "row", r, row_free);
	for (int i = 0; i < N_TAGS; i++) {
		GtkWidget *eb = gtk_event_box_new();
		gtk_event_box_set_visible_window(GTK_EVENT_BOX(eb), FALSE);
		gtk_widget_set_size_request(eb, 20, 20);
		gtk_widget_add_events(eb, GDK_BUTTON_PRESS_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
		g_object_set_data(G_OBJECT(eb), "tag", GINT_TO_POINTER(i));
		g_signal_connect(eb, "draw", G_CALLBACK(row_dot_draw), r);
		g_signal_connect(eb, "button-press-event", G_CALLBACK(row_click), r);
		g_signal_connect(eb, "enter-notify-event", G_CALLBACK(row_cross), r);
		g_signal_connect(eb, "leave-notify-event", G_CALLBACK(row_cross), r);
		gtk_widget_set_app_paintable(eb, TRUE);
		r->btn[i] = eb;
		gtk_box_pack_start(GTK_BOX(h), eb, FALSE, FALSE, 0);
	}
	row_sync(r);
	return h;
}
