/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Notifications tab: today's notifications and yesterday's, newest first, as the
 * menu bar showed them, each day with an × to clear it.
 *
 * The menu bar (g4-shell, which shows the banners) keeps the history: one line of JSON
 * per notification, appended to ~/.cache/g4linux/notifications.jsonl as it comes:
 *
 *   {"time": 1797480000, "app": "Calendar", "icon": "g4-calendar",
 *    "summary": "Dentist", "body": "Today, 3 pm to 4 pm"}
 *
 * time: seconds since 1970; icon: a theme icon's name, or ""; summary: plain text;
 * body: the safe Pango markup the menu bar shows (bold, italic, underline). A
 * notification replaced (the same id, updated) is written again: the newest line for
 * it wins, by "id" if the line has one. Today reads it, never writes it except to
 * clear a day (the file written again without those lines). */
#include "today.h"

#include <json-glib/json-glib.h>
#include <string.h>

static GtkWidget *view, *list;

typedef struct {
	gint64 time;
	char *app, *icon, *summary, *body;
	gint64 id;
} Note;

static void note_free(Note *n)
{
	g_free(n->app);
	g_free(n->icon);
	g_free(n->summary);
	g_free(n->body);
	g_free(n);
}

char *notes_path(void)
{
	return g_build_filename(g_get_user_cache_dir(), "g4linux", "notifications.jsonl", NULL);
}

static gint64 day_start(int ago)
{
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autoptr(GDateTime) d = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
						       g_date_time_get_day_of_month(now), 0, 0, 0);
	g_autoptr(GDateTime) back = g_date_time_add_days(d, -ago);
	return g_date_time_to_unix(back);
}

static const char *member(JsonObject *o, const char *k)
{
	JsonNode *n = json_object_get_member(o, k);
	return n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : "";
}

/* Today's and yesterday's, newest first. */
static GPtrArray *read_notes(void)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)note_free);
	g_autofree char *path = notes_path(), *text = NULL;
	gsize len;
	if (!g_file_get_contents(path, &text, &len, NULL) || len > 4 * 1024 * 1024)
		return out;
	gint64 since = day_start(1);
	g_autoptr(JsonParser) p = json_parser_new();
	g_autoptr(GHashTable) ids = g_hash_table_new(g_int64_hash, g_int64_equal);
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (int i = g_strv_length(lines) - 1; i >= 0; i--) {
		if (!*lines[i] || !json_parser_load_from_data(p, lines[i], -1, NULL))
			continue;
		JsonNode *root = json_parser_get_root(p);
		if (!root || !JSON_NODE_HOLDS_OBJECT(root))
			continue;
		JsonObject *o = json_node_get_object(root);
		gint64 t = json_object_has_member(o, "time") ? json_object_get_int_member(o, "time") : 0;
		if (t < since)
			continue;
		Note *n = g_new0(Note, 1);
		n->time = t;
		n->id = json_object_has_member(o, "id") ? json_object_get_int_member(o, "id") : 0;
		if (n->id && g_hash_table_contains(ids, &n->id)) {
			g_free(n);                  /* an older version of one replaced */
			continue;
		}
		n->app = g_strdup(member(o, "app"));
		n->icon = g_strdup(member(o, "icon"));
		n->summary = g_strdup(member(o, "summary"));
		n->body = g_strdup(member(o, "body"));
		g_ptr_array_add(out, n);
		if (n->id)
			g_hash_table_add(ids, &n->id);
	}
	return out;
}

/* Clear a day: the file again without its lines. */
/* The app's icon, 16 pixels: a theme icon's name, or a file (as a notification's
 * app_icon may be); else a general one, as one that's not installed would be blank. */
static GtkWidget *note_icon(const char *icon)
{
	GtkWidget *img = NULL;
	if (g_str_has_prefix(icon, "/") || g_str_has_prefix(icon, "file://")) {
		g_autofree char *path = g_str_has_prefix(icon, "file://") ? g_filename_from_uri(icon, NULL, NULL) : g_strdup(icon);
		g_autoptr(GdkPixbuf) p = path ? gdk_pixbuf_new_from_file_at_size(path, 16, 16, NULL) : NULL;
		if (p)
			img = gtk_image_new_from_pixbuf(p);
	} else if (*icon && gtk_icon_theme_has_icon(gtk_icon_theme_get_default(), icon)) {
		img = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU);
	}
	if (!img)
		img = gtk_image_new_from_icon_name("dialog-information", GTK_ICON_SIZE_MENU);
	gtk_image_set_pixel_size(GTK_IMAGE(img), 16);
	return img;
}

static void clear_day(GtkButton *b, gpointer u)
{
	(void)b;
	int ago = GPOINTER_TO_INT(u);
	gint64 from = day_start(ago), to = ago ? day_start(ago - 1) : G_MAXINT64;
	g_autofree char *path = notes_path(), *text = NULL;
	if (!g_file_get_contents(path, &text, NULL, NULL))
		return;
	GString *keep = g_string_new("");
	g_autoptr(JsonParser) p = json_parser_new();
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	for (int i = 0; lines[i]; i++) {
		if (!*lines[i])
			continue;
		gint64 t = 0;
		if (json_parser_load_from_data(p, lines[i], -1, NULL)) {
			JsonNode *root = json_parser_get_root(p);
			if (root && JSON_NODE_HOLDS_OBJECT(root) && json_object_has_member(json_node_get_object(root), "time"))
				t = json_object_get_int_member(json_node_get_object(root), "time");
		}
		if (t >= from && t < to)
			continue;
		g_string_append(keep, lines[i]);
		g_string_append_c(keep, '\n');
	}
	g_file_set_contents_full(path, keep->str, (gssize)keep->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
	g_string_free(keep, TRUE);
	notes_update();
	panel_regrab();
}

static GtkWidget *label(const char *text, const char *cls, gboolean markup, int lines)
{
	GtkWidget *l = gtk_label_new(NULL);
	if (markup && pango_parse_markup(text, -1, 0, NULL, NULL, NULL, NULL))
		gtk_label_set_markup(GTK_LABEL(l), text);
	else
		gtk_label_set_text(GTK_LABEL(l), text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), lines > 1);
	gtk_label_set_line_wrap_mode(GTK_LABEL(l), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_lines(GTK_LABEL(l), lines);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 36);
	if (cls)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), cls);
	return l;
}

static GtkWidget *day_head(const char *title, int ago)
{
	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(h), "day-head");
	gtk_box_pack_start(GTK_BOX(h), label(title, "day-title", FALSE, 1), TRUE, TRUE, 0);
	GtkWidget *x = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
	gtk_style_context_add_class(gtk_widget_get_style_context(x), "clear-day");
	gtk_widget_set_tooltip_text(x, "Clear");
	gtk_widget_set_valign(x, GTK_ALIGN_CENTER);
	g_signal_connect(x, "clicked", G_CALLBACK(clear_day), GINT_TO_POINTER(ago));
	gtk_box_pack_end(GTK_BOX(h), x, FALSE, FALSE, 0);
	return h;
}

void notes_update(void)
{
	if (!list)
		return;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_autoptr(GPtrArray) notes = read_notes();
	gint64 today = day_start(0), now = g_get_real_time() / G_USEC_PER_SEC;
	int shown_day = -1;
	for (guint i = 0; i < notes->len; i++) {
		Note *n = notes->pdata[i];
		int ago = n->time >= today ? 0 : 1;
		if (ago != shown_day) {
			gtk_box_pack_start(GTK_BOX(list), day_head(ago ? "Yesterday" : "Today", ago), FALSE, FALSE, 0);
			shown_day = ago;
		}
		GtkWidget *body;
		GtkWidget *card = card_new(NULL, NULL, &body);
		GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
		gtk_style_context_add_class(gtk_widget_get_style_context(head), "card-head");
		gtk_box_pack_start(GTK_BOX(head), note_icon(n->icon), FALSE, FALSE, 0);
		g_autofree char *app = g_utf8_strup(*n->app ? n->app : "Notification", -1);
		gtk_box_pack_start(GTK_BOX(head), label(app, "card-title", FALSE, 1), TRUE, TRUE, 0);
		g_autofree char *at = clock_text(n->time, FALSE);
		g_autofree char *when = now - n->time < 60 ? g_strdup("now") : ago ? g_strdup_printf("Yesterday, %s", at) : g_strdup(at);
		gtk_box_pack_end(GTK_BOX(head), label(when, "dim", FALSE, 1), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(card), head, FALSE, FALSE, 0);
		gtk_box_reorder_child(GTK_BOX(card), head, 0);
		if (*n->summary)
			gtk_box_pack_start(GTK_BOX(body), label(n->summary, "note-title", FALSE, 2), FALSE, FALSE, 0);
		if (*n->body)
			gtk_box_pack_start(GTK_BOX(body), label(n->body, "note-body", TRUE, 4), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(list), card, FALSE, FALSE, 0);
	}
	if (!notes->len) {
		GtkWidget *none = label("No Notifications", "none", FALSE, 1);
		gtk_label_set_xalign(GTK_LABEL(none), .5);
		gtk_widget_set_margin_top(none, 120);
		gtk_box_pack_start(GTK_BOX(list), none, FALSE, FALSE, 0);
	}
	gtk_widget_show_all(list);
}

GtkWidget *notes_view(void)
{
	view = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(view), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(list), 10);
	gtk_container_add(GTK_CONTAINER(view), list);
	return view;
}
