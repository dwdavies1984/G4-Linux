/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The message: who it's from (with their initials in a circle, as the Mac shows
 * people it doesn't have a picture of), when, the subject and who else it went to
 * (Details for the full addresses), the attachments, and the text.
 *
 * Plain text is shown in a text view: quoted lines indented and coloured by depth,
 * links you can click, the signature in grey. HTML is shown in WebKit (web.c, a module
 * loaded the first time it's needed) with JavaScript off (page scripts never run), in a
 * private, forgetful web context, with a content filter that blocks everything from the
 * network until you choose Load Remote Content for that message: so a sender can't
 * learn when you read their mail, or from where. Pictures sent inside the message (cid:)
 * are shown. Links open in the browser, never in the message. Without WebKit (make
 * WEBKIT=0, or the module missing), HTML is shown as text.
 *
 * Opening an attachment writes it to a folder only you can read and hands it to the
 * program G4 Linux uses for its type; programs and scripts are only ever saved. */
#include "mail.h"
#include "g4print.h"
#include <glib/gstdio.h>
#ifdef HAVE_WEBKIT
#include "web.h"
#include <gmodule.h>
#endif

struct Viewer {
	GtkWidget *root, *stack, *empty_label;
	GtkWidget *thread_box;
	GtkWidget *avatar, *sender, *date, *subject, *to_line, *details_btn, *details_grid;
	GtkWidget *banner, *banner_label, *banner_btn;
	GtkWidget *attach_flow;
	GtkWidget *body_stack, *text_view, *loading;
	GtkTextBuffer *buf;
	gint64 msg;
	Msg *m;
	Message *parsed;
	GArray *thread;
	char *initials;
	gboolean remote_ok, is_draft;
	char *html;                 /* the HTML shown, for loading it again with pictures */
#ifdef HAVE_WEBKIT
	MailWeb *web;               /* (made the first time an HTML message is shown) */
#endif
};

static void add_class(GtkWidget *w, const char *c)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), c);
}

GtkWidget *viewer_widget(Viewer *v) { return v->root; }

/* Print: the message's From, To, Cc, Date and Subject, then its words (an HTML message's as text, its links
 * kept), through GTK's print dialog (g4print.h), whose Print to File makes a PDF. */
void viewer_print(Viewer *v, GtkWindow *parent)
{
	Message *m = v->parsed;
	if (!v->msg || !m)
		return;
	GString *g = g_string_new("");
	const char *names[] = {"From", "To", "Cc", "Date"};
	const char *values[] = {m->from, m->to, m->cc, m->date_s};
	for (guint i = 0; i < G_N_ELEMENTS(names); i++)
		if (values[i] && *values[i]) {
			g_autofree char *e = g_markup_escape_text(values[i], -1);
			g_string_append_printf(g, "<span foreground=\"#666666\">%s:</span> %s\n", names[i], e);
		}
	g_autofree char *subject = g_markup_escape_text(m->subject && *m->subject ? m->subject : "(no subject)", -1);
	g_string_append_printf(g, "<span size=\"large\" weight=\"bold\">%s</span>\n\n", subject);
	g_autofree char *text = NULL;
	if (v->html && gtk_stack_get_visible_child_name(GTK_STACK(v->body_stack)) &&
	    !g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(v->body_stack)), "html"))
		text = html_to_text(v->html, strlen(v->html));
	else {
		GtkTextIter a, b;
		gtk_text_buffer_get_bounds(v->buf, &a, &b);
		text = gtk_text_buffer_get_text(v->buf, &a, &b, FALSE);
	}
	g_autofree char *body = g_markup_escape_text(text ? text : "", -1);
	g_string_append(g, body);
	g_autofree char *markup = g_string_free(g, FALSE);
	g4_print_markup(parent, m->subject && *m->subject ? m->subject : "Message", markup);
}
gint64 viewer_msg(Viewer *v) { return v->msg; }
Message *viewer_message(Viewer *v) { return v->parsed; }

static Account *account_of_msg(Msg *m)
{
	Folder *f = m ? store_folder(ui_db, m->folder) : NULL;
	Account *a = f ? account_by_id(f->account) : NULL;
	folder_free(f);
	return a;
}

/* ---- The avatar ---- */

static gboolean on_avatar(GtkWidget *w, cairo_t *cr, Viewer *v)
{
	int s = MIN(gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, s);
	cairo_pattern_add_color_stop_rgb(g, 0, .66, .67, .7);
	cairo_pattern_add_color_stop_rgb(g, 1, .53, .54, .58);
	cairo_arc(cr, s / 2.0, s / 2.0, s / 2.0, 0, 2 * G_PI);
	cairo_set_source(cr, g);
	cairo_fill(cr);
	cairo_pattern_destroy(g);
	if (v->initials) {
		PangoLayout *l = gtk_widget_create_pango_layout(w, v->initials);
		PangoFontDescription *f = pango_font_description_from_string("Inter Medium");
		pango_font_description_set_absolute_size(f, s * .42 * PANGO_SCALE);
		pango_layout_set_font_description(l, f);
		int tw, th;
		pango_layout_get_pixel_size(l, &tw, &th);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, (s - tw) / 2.0, (s - th) / 2.0);
		pango_cairo_show_layout(cr, l);
		pango_font_description_free(f);
		g_object_unref(l);
	}
	return FALSE;
}

static char *initials_of(const char *name)
{
	GString *o = g_string_new(NULL);
	if (!name || !*name)
		return g_string_free(o, FALSE);
	gchar **w = g_strsplit_set(name, " .-_@\"'", -1);
	int n = 0, last = -1;
	for (int i = 0; w[i]; i++)
		if (*w[i] && g_unichar_isalpha(g_utf8_get_char(w[i])))
			last = i;
	for (int i = 0; w[i] && n < 1; i++)
		if (*w[i] && g_unichar_isalpha(g_utf8_get_char(w[i]))) {
			g_string_append_unichar(o, g_unichar_toupper(g_utf8_get_char(w[i])));
			n++;
			if (i == last)
				last = -1;
		}
	if (last > 0)
		g_string_append_unichar(o, g_unichar_toupper(g_utf8_get_char(w[last])));
	g_strfreev(w);
	return g_string_free(o, FALSE);
}

/* ---- Plain text ---- */

static void setup_tags(Viewer *v)
{
	GtkTextTagTable *t = gtk_text_buffer_get_tag_table(v->buf);
	GtkTextTag *tag;
	const char *names[] = {"link", "q1", "q2", "q3", "sig"};
	for (gsize i = 0; i < G_N_ELEMENTS(names); i++)
		if ((tag = gtk_text_tag_table_lookup(t, names[i])))
			gtk_text_tag_table_remove(t, tag);
	gtk_text_buffer_create_tag(v->buf, "link", "foreground", dark ? "#3b94ff" : "#0a68d8", "underline", PANGO_UNDERLINE_SINGLE, NULL);
	gtk_text_buffer_create_tag(v->buf, "q1", "foreground", dark ? "#5aa8ff" : "#1a5fb4", "left-margin", 40, NULL);
	gtk_text_buffer_create_tag(v->buf, "q2", "foreground", dark ? "#6dd18a" : "#2e8a3e", "left-margin", 56, NULL);
	gtk_text_buffer_create_tag(v->buf, "q3", "foreground", dark ? "#c896f0" : "#7d3c98", "left-margin", 72, NULL);
	gtk_text_buffer_create_tag(v->buf, "sig", "foreground", dark ? "#98989d" : "#8e8e93", NULL);
}

static void insert_links(Viewer *v, GtkTextIter *start_line, const char *line, GtkTextTag *base)
{
	static GRegex *re;
	if (!re)
		re = g_regex_new("(https?://|mailto:|www\\.)[^\\s<>\"']+[^\\s<>\"'.,;:!?)\\]]", G_REGEX_CASELESS | G_REGEX_OPTIMIZE, 0, NULL);
	GMatchInfo *mi = NULL;
	int off0 = gtk_text_iter_get_offset(start_line);
	g_regex_match(re, line, 0, &mi);
	while (g_match_info_matches(mi)) {
		int s, e;
		g_match_info_fetch_pos(mi, 0, &s, &e);
		GtkTextIter a, b;
		gtk_text_buffer_get_iter_at_offset(v->buf, &a, off0 + (int)g_utf8_pointer_to_offset(line, line + s));
		gtk_text_buffer_get_iter_at_offset(v->buf, &b, off0 + (int)g_utf8_pointer_to_offset(line, line + e));
		gtk_text_buffer_apply_tag_by_name(v->buf, "link", &a, &b);
		g_match_info_next(mi, NULL);
	}
	g_match_info_free(mi);
	(void)base;
}

static void show_text(Viewer *v, const char *text)
{
	setup_tags(v);
	gtk_text_buffer_set_text(v->buf, "", 0);
	GtkTextIter end;
	gchar **lines = g_strsplit(text ? text : "", "\n", -1);
	gboolean sig = FALSE;
	for (int i = 0; lines[i]; i++) {
		char *l = lines[i];
		int depth = 0;
		const char *c = l;
		while (*c == '>' || (*c == ' ' && c[1] == '>')) {
			if (*c == '>')
				depth++;
			c++;
		}
		if (depth && *c == ' ')
			c++;
		if (!strcmp(l, "-- ") || !strcmp(l, "--"))
			sig = TRUE;
		gtk_text_buffer_get_end_iter(v->buf, &end);
		int start = gtk_text_iter_get_offset(&end);
		const char *tag = depth >= 3 ? "q3" : depth == 2 ? "q2" : depth == 1 ? "q1" : sig ? "sig" : NULL;
		const char *shown = depth ? c : l;
		if (tag)
			gtk_text_buffer_insert_with_tags_by_name(v->buf, &end, shown, -1, tag, NULL);
		else
			gtk_text_buffer_insert(v->buf, &end, shown, -1);
		GtkTextIter st;
		gtk_text_buffer_get_iter_at_offset(v->buf, &st, start);
		insert_links(v, &st, shown, NULL);
		if (lines[i + 1]) {
			gtk_text_buffer_get_end_iter(v->buf, &end);
			gtk_text_buffer_insert(v->buf, &end, "\n", 1);
		}
	}
	g_strfreev(lines);
	GtkTextIter s;
	gtk_text_buffer_get_start_iter(v->buf, &s);
	gtk_text_buffer_place_cursor(v->buf, &s);
	GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(v->text_view));
	gtk_adjustment_set_value(adj, 0);
	gtk_stack_set_visible_child_name(GTK_STACK(v->body_stack), "text");
}

static gboolean on_text_click(GtkWidget *w, GdkEventButton *e, Viewer *v)
{
	if (e->type != GDK_BUTTON_RELEASE || e->button != 1)
		return FALSE;
	GtkTextIter it;
	int bx, by;
	gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(w), GTK_TEXT_WINDOW_WIDGET, (int)e->x, (int)e->y, &bx, &by);
	gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(w), &it, bx, by);
	GtkTextTag *link = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(v->buf), "link");
	GtkTextIter a, b;
	if (gtk_text_buffer_get_selection_bounds(v->buf, &a, &b) || !gtk_text_iter_has_tag(&it, link))
		return FALSE;
	a = b = it;
	if (!gtk_text_iter_starts_tag(&a, link))
		gtk_text_iter_backward_to_tag_toggle(&a, link);
	gtk_text_iter_forward_to_tag_toggle(&b, link);
	char *url = gtk_text_buffer_get_text(v->buf, &a, &b, FALSE);
	char *full = g_str_has_prefix(url, "www.") ? g_strconcat("https://", url, NULL) : g_strdup(url);
	open_uri(GTK_WINDOW(gtk_widget_get_toplevel(w)), full);
	g_free(full);
	g_free(url);
	return TRUE;
}

static gboolean on_text_motion(GtkWidget *w, GdkEventMotion *e, Viewer *v)
{
	GtkTextIter it;
	int bx, by;
	gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(w), GTK_TEXT_WINDOW_WIDGET, (int)e->x, (int)e->y, &bx, &by);
	gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(w), &it, bx, by);
	GtkTextTag *link = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(v->buf), "link");
	GdkWindow *gw = gtk_text_view_get_window(GTK_TEXT_VIEW(w), GTK_TEXT_WINDOW_TEXT);
	static GdkCursor *hand, *ibeam;
	if (!hand) {
		hand = gdk_cursor_new_from_name(gdk_window_get_display(gw), "pointer");
		ibeam = gdk_cursor_new_from_name(gdk_window_get_display(gw), "text");
	}
	gdk_window_set_cursor(gw, link && gtk_text_iter_has_tag(&it, link) ? hand : ibeam);
	return FALSE;
}

/* ---- HTML ---- */

#ifdef HAVE_WEBKIT
/* WebKit's view, loaded with its libraries the first time it's needed (web.h). */
static const MailWebApi *web_api(void)
{
	static const MailWebApi *api;
	static gboolean tried;
	if (tried)
		return api;
	tried = TRUE;
	const char *path = g_getenv("G4_MAIL_WEB_MODULE");
	GModule *m = g_module_open(path ? path : MAIL_WEB_MODULE, G_MODULE_BIND_LAZY | G_MODULE_BIND_LOCAL);
	gpointer sym = NULL;
	if (m && g_module_symbol(m, MAIL_WEB_SYMBOL, &sym)) {
		g_module_make_resident(m);
		api = sym;
	} else {
		g_printerr("g4-mail: no HTML view (%s): HTML is shown as text\n", g_module_error());
		if (m)
			g_module_close(m);
	}
	return api;
}

static GBytes *web_picture(gpointer u, const char *cid, char **mime)
{
	Viewer *v = u;
	const Part *p = v->parsed ? mime_find_cid(v->parsed, cid) : NULL;
	if (!p || strcmp(p->type, "image"))
		return NULL;
	*mime = g_strdup_printf("%s/%s", p->type, p->subtype);
	return mime_decode_body(p);
}

static void web_open(GtkWidget *from, const char *uri)
{
	open_uri(GTK_WINDOW(gtk_widget_get_toplevel(from)), uri);
}

static void web_fallback(gpointer u)
{
	Viewer *v = u;
	char *t = html_to_text(v->html, strlen(v->html));
	show_text(v, t);
	g_free(t);
}
#endif

static void show_html(Viewer *v, const char *html)
{
	/* (html may be v->html itself: copied before the old one goes) */
	char *copy = g_strdup(html);
	g_free(v->html);
	v->html = copy;
#ifdef HAVE_WEBKIT
	const MailWebApi *api = web_api();
	if (api) {
		static const MailWebHooks hooks = {web_picture, web_open, web_fallback};
		if (!v->web)
			v->web = api->create(GTK_STACK(v->body_stack), &hooks, v);
		api->load(v->web, v->html, v->remote_ok);
		return;
	}
#endif
	char *t = html_to_text(v->html, strlen(v->html));
	show_text(v, t);
	g_free(t);
}

static void on_load_remote(GtkButton *b, Viewer *v)
{
	(void)b;
	if (v->is_draft) {
		compose_from(C_DRAFT, v->msg, v->parsed);
		return;
	}
	v->remote_ok = TRUE;
	gtk_widget_hide(v->banner);
	if (v->html)
		show_html(v, v->html);
}

/* ---- Attachments ---- */

static gboolean dangerous(const char *mime, const char *name)
{
	static const char *const bad[] = {"application/x-executable", "application/x-sharedlib", "application/x-shellscript",
					  "text/x-shellscript", "application/x-desktop", "application/x-msdownload",
					  "application/x-ms-dos-executable", "application/x-perl", "text/x-python",
					  "application/x-python-code", "application/x-java-archive", "application/vnd.microsoft.portable-executable"};
	for (gsize i = 0; i < G_N_ELEMENTS(bad); i++)
		if (mime && !g_ascii_strcasecmp(mime, bad[i]))
			return TRUE;
	static const char *const ext[] = {".sh", ".desktop", ".exe", ".bat", ".cmd", ".jar", ".py", ".pl", ".run", ".bin", ".AppImage"};
	for (gsize i = 0; name && i < G_N_ELEMENTS(ext); i++)
		if (g_str_has_suffix(name, ext[i]))
			return TRUE;
	return FALSE;
}

static char *part_name(const Part *p)
{
	if (p->filename && *p->filename)
		return g_strdup(p->filename);
	if (!strcmp(p->type, "message") && p->kids && p->kids->len) {
		const Part *k = p->kids->pdata[0];
		char *s = mime_header_decoded(k->head, k->head_len, "Subject");
		char *n = g_strdup_printf("%s.eml", s && *s ? s : "Message");
		g_strdelimit(n, "/\\", '-');
		g_free(s);
		return n;
	}
	if (!strcmp(p->type, "message"))
		return g_strdup("Message.eml");
	if (!strcmp(p->type, "text"))
		return g_strdup(!strcmp(p->subtype, "html") ? "Attachment.html" : "Attachment.txt");
	return g_strdup("Attachment");
}

static char *unique_path(const char *dir, const char *name)
{
	char *p = g_build_filename(dir, name, NULL);
	if (!g_file_test(p, G_FILE_TEST_EXISTS))
		return p;
	g_free(p);
	const char *dot = strrchr(name, '.');
	char *stem = dot && dot != name ? g_strndup(name, dot - name) : g_strdup(name);
	const char *ext = dot && dot != name ? dot : "";
	for (int i = 2; i < 1000; i++) {
		char *n = g_strdup_printf("%s %d%s", stem, i, ext);
		p = g_build_filename(dir, n, NULL);
		g_free(n);
		if (!g_file_test(p, G_FILE_TEST_EXISTS))
			break;
		g_clear_pointer(&p, g_free);
	}
	g_free(stem);
	return p;
}

void open_attachment(GtkWindow *parent, const Part *p, gboolean save)
{
	GBytes *b = !strcmp(p->type, "message") ? g_bytes_new(p->body, p->body_len) : mime_decode_body(p);
	char *name = part_name(p);
	char *mime = g_strdup_printf("%s/%s", p->type, p->subtype);
	gsize n;
	const char *d = g_bytes_get_data(b, &n);
	GError *e = NULL;
	if (save) {
		char *dl = setting_str("downloads", g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD) ? g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD)
										: g_get_home_dir());
		g_mkdir_with_parents(dl, 0755);
		char *path = unique_path(dl, name);
		if (!path || !g_file_set_contents(path, d ? d : "", n, &e)) {
			message_dialog(parent, GTK_MESSAGE_WARNING, "Mail couldn’t save the attachment.", e ? e->message : NULL);
			g_clear_error(&e);
		} else {
			/* in Downloads, readable as ordinary files are */
			g_chmod(path, 0644);
		}
		g_free(path);
		g_free(dl);
	} else if (dangerous(mime, name)) {
		message_dialog(parent, GTK_MESSAGE_WARNING, "Mail doesn’t open programs or scripts sent by email.",
			       "If you trust where it came from, save it to Downloads and open it from there.");
	} else {
		char hex[17];
		random_hex(hex, 8);
		char *dir = g_build_filename(dir_runtime(), hex, NULL);
		g_mkdir_with_parents(dir, 0700);
		char *path = g_build_filename(dir, name, NULL);
		if (g_file_set_contents_full(path, d ? d : "", n, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &e)) {
			char *uri = g_filename_to_uri(path, NULL, NULL);
			if (!g_app_info_launch_default_for_uri(uri, NULL, &e)) {
				message_dialog(parent, GTK_MESSAGE_WARNING, "There’s no program to open this attachment.", e->message);
				g_clear_error(&e);
			}
			g_free(uri);
		} else {
			message_dialog(parent, GTK_MESSAGE_WARNING, "Mail couldn’t open the attachment.", e->message);
			g_clear_error(&e);
		}
		g_free(path);
		g_free(dir);
	}
	g_free(mime);
	g_free(name);
	g_bytes_unref(b);
}

static void on_chip(GtkButton *b, Viewer *v)
{
	const Part *p = g_object_get_data(G_OBJECT(b), "part");
	if (p && v->parsed)
		open_attachment(GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(b))), p, FALSE);
}

static void on_save_one(GtkMenuItem *m, Viewer *v)
{
	(void)v;
	const Part *p = g_object_get_data(G_OBJECT(m), "part");
	open_attachment(main_window, p, TRUE);
}

static void on_open_one(GtkMenuItem *m, Viewer *v)
{
	(void)v;
	const Part *p = g_object_get_data(G_OBJECT(m), "part");
	open_attachment(main_window, p, FALSE);
}

static gboolean on_chip_press(GtkWidget *w, GdkEventButton *e, Viewer *v)
{
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	const Part *p = g_object_get_data(G_OBJECT(w), "part");
	GtkWidget *m = gtk_menu_new();
	GtkWidget *o = gtk_menu_item_new_with_label("Open Attachment");
	GtkWidget *s = gtk_menu_item_new_with_label("Save to Downloads");
	g_object_set_data(G_OBJECT(o), "part", (gpointer)p);
	g_object_set_data(G_OBJECT(s), "part", (gpointer)p);
	g_signal_connect(o, "activate", G_CALLBACK(on_open_one), v);
	g_signal_connect(s, "activate", G_CALLBACK(on_save_one), v);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), o);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), s);
	gtk_widget_show_all(m);
	gtk_menu_popup_at_pointer(GTK_MENU(m), (GdkEvent *)e);
	return TRUE;
}

static void on_save_all(GtkButton *b, Viewer *v)
{
	(void)b;
	if (!v->parsed)
		return;
	GPtrArray *att = g_ptr_array_new();
	mime_attachments(v->parsed, att);
	for (guint i = 0; i < att->len; i++)
		open_attachment(main_window, att->pdata[i], TRUE);
	g_ptr_array_free(att, TRUE);
}

static void show_attachments(Viewer *v, const char *html)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(v->attach_flow));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	GPtrArray *att = g_ptr_array_new();
	if (v->parsed)
		mime_attachments(v->parsed, att);
	int shown = 0;
	for (guint i = 0; i < att->len; i++) {
		const Part *p = att->pdata[i];
		/* pictures the HTML shows itself aren't listed */
		if (html && p->cid) {
			char *ref = g_strdup_printf("cid:%s", p->cid);
			gboolean used = strstr(html, ref) != NULL;
			g_free(ref);
			if (used)
				continue;
		}
		char *name = part_name(p);
		char *mime = g_strdup_printf("%s/%s", p->type, p->subtype);
		char *ct = g_content_type_from_mime_type(mime);
		GIcon *icon = g_content_type_get_icon(ct ? ct : "application/octet-stream");
		GBytes *dec = mime_decode_body(p);
		char *size = fmt_size((gint64)g_bytes_get_size(dec));
		g_bytes_unref(dec);
		GtkWidget *btn = gtk_button_new();
		add_class(btn, "chip");
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
		gtk_box_pack_start(GTK_BOX(box), gtk_image_new_from_gicon(icon, GTK_ICON_SIZE_DND), FALSE, FALSE, 0);
		GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
		GtkWidget *nl = gtk_label_new(name);
		gtk_label_set_xalign(GTK_LABEL(nl), 0);
		gtk_label_set_ellipsize(GTK_LABEL(nl), PANGO_ELLIPSIZE_MIDDLE);
		gtk_label_set_max_width_chars(GTK_LABEL(nl), 26);
		GtkWidget *sl = gtk_label_new(size);
		gtk_label_set_xalign(GTK_LABEL(sl), 0);
		add_class(sl, "meta");
		gtk_box_pack_start(GTK_BOX(tb), nl, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(tb), sl, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), tb, FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(btn), box);
		g_object_set_data(G_OBJECT(btn), "part", (gpointer)p);
		gtk_widget_set_tooltip_text(btn, "Click to open; right-click to save");
		g_signal_connect(btn, "clicked", G_CALLBACK(on_chip), v);
		g_signal_connect(btn, "button-press-event", G_CALLBACK(on_chip_press), v);
		gtk_flow_box_insert(GTK_FLOW_BOX(v->attach_flow), btn, -1);
		g_object_unref(icon);
		g_free(ct);
		g_free(mime);
		g_free(size);
		g_free(name);
		shown++;
	}
	if (shown > 1) {
		GtkWidget *all = gtk_button_new_with_label("Save All");
		add_class(all, "chip");
		g_signal_connect(all, "clicked", G_CALLBACK(on_save_all), v);
		gtk_flow_box_insert(GTK_FLOW_BOX(v->attach_flow), all, -1);
	}
	gtk_widget_set_visible(gtk_widget_get_parent(v->attach_flow), shown > 0);
	gtk_widget_show_all(v->attach_flow);
	g_ptr_array_free(att, TRUE);
}

/* ---- The header ---- */

static void grid_row(GtkWidget *grid, int row, const char *key, const char *value)
{
	if (!value || !*value)
		return;
	GtkWidget *k = gtk_label_new(key);
	gtk_label_set_xalign(GTK_LABEL(k), 1);
	gtk_label_set_yalign(GTK_LABEL(k), 0);
	add_class(k, "meta");
	GtkWidget *val = gtk_label_new(value);
	gtk_label_set_xalign(GTK_LABEL(val), 0);
	gtk_label_set_line_wrap(GTK_LABEL(val), TRUE);
	gtk_label_set_line_wrap_mode(GTK_LABEL(val), PANGO_WRAP_WORD_CHAR);
	gtk_label_set_selectable(GTK_LABEL(val), TRUE);
	add_class(val, "meta");
	gtk_grid_attach(GTK_GRID(grid), k, 0, row, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), val, 1, row, 1, 1);
}

static char *names_of(const char *list)
{
	GPtrArray *l = addr_parse(list);
	GString *s = g_string_new(NULL);
	for (guint i = 0; i < l->len; i++) {
		Addr *a = l->pdata[i];
		g_string_append_printf(s, "%s%s", s->len ? ", " : "", a->name ? a->name : a->addr);
	}
	addr_list_free(l);
	return g_string_free(s, FALSE);
}

static void fill_header(Viewer *v)
{
	Msg *m = v->m;
	const char *who = m->from_name && *m->from_name ? m->from_name : m->from_addr ? m->from_addr : "";
	gtk_label_set_text(GTK_LABEL(v->sender), who);
	char *d = fmt_long_date(v->parsed && v->parsed->date ? v->parsed->date : m->date);
	gtk_label_set_text(GTK_LABEL(v->date), d);
	g_free(d);
	gtk_label_set_text(GTK_LABEL(v->subject), m->subject && *m->subject ? m->subject : "(No Subject)");
	char *to = names_of(m->to_list), *cc = names_of(m->cc_list);
	char *line = *cc ? g_strdup_printf("To: %s   Cc: %s", to, cc) : *to ? g_strdup_printf("To: %s", to) : g_strdup("");
	gtk_label_set_text(GTK_LABEL(v->to_line), line);
	g_free(line);
	g_free(to);
	g_free(cc);
	g_free(v->initials);
	v->initials = initials_of(who);
	gtk_widget_queue_draw(v->avatar);
	/* Details: the addresses in full */
	GList *kids = gtk_container_get_children(GTK_CONTAINER(v->details_grid));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	char *from = m->from_name && *m->from_name ? g_strdup_printf("%s <%s>", m->from_name, m->from_addr ? m->from_addr : "")
						   : g_strdup(m->from_addr);
	grid_row(v->details_grid, 0, "From:", v->parsed && v->parsed->from ? v->parsed->from : from);
	grid_row(v->details_grid, 1, "To:", v->parsed ? v->parsed->to : m->to_list);
	grid_row(v->details_grid, 2, "Cc:", v->parsed ? v->parsed->cc : m->cc_list);
	grid_row(v->details_grid, 3, "Reply-To:", v->parsed ? v->parsed->reply_to : m->reply_to);
	Account *a = account_of_msg(m);
	if (a && a->tls_summary)
		grid_row(v->details_grid, 4, "Connection:", a->tls_summary);
	g_free(from);
	/* (the rows shown; the grid itself only when Details is clicked) */
	gboolean open = gtk_widget_get_visible(v->details_grid);
	gtk_widget_show_all(v->details_grid);
	gtk_widget_set_visible(v->details_grid, open);
}

static void on_details(GtkButton *b, Viewer *v)
{
	gboolean show = !gtk_widget_get_visible(v->details_grid);
	gtk_widget_set_visible(v->details_grid, show);
	GtkWidget *l = gtk_bin_get_child(GTK_BIN(b));
	gtk_label_set_text(GTK_LABEL(l), show ? "Hide" : "Details");
}

/* ---- The conversation's other messages ---- */

static void show_one(Viewer *v, gint64 msg);

static void on_thread_pick(GtkButton *b, Viewer *v)
{
	gint64 id = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(b), "msg"));
	show_one(v, id);
}

static void fill_thread(Viewer *v)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(v->thread_box));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	if (!v->thread || v->thread->len < 2) {
		gtk_widget_hide(v->thread_box);
		return;
	}
	char *t = g_strdup_printf("%u messages in this conversation", v->thread->len);
	GtkWidget *h = gtk_label_new(t);
	g_free(t);
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	add_class(h, "meta");
	gtk_box_pack_start(GTK_BOX(v->thread_box), h, FALSE, FALSE, 2);
	for (guint i = 0; i < v->thread->len && i < 12; i++) {
		gint64 id = g_array_index(v->thread, gint64, i);
		Msg *m = store_msg(ui_db, id);
		if (!m)
			continue;
		char *d = fmt_list_date(m->date);
		char *who = g_markup_escape_text(m->from_name && *m->from_name ? m->from_name : m->from_addr ? m->from_addr : "", -1);
		char *pv = g_markup_escape_text(m->preview ? m->preview : "", -1);
		char *mk = g_strdup_printf("%s<b>%s</b>  <span alpha='60%%'>%s — %s</span>", id == v->msg ? "▸ " : "", who, d, pv);
		GtkWidget *b = gtk_button_new();
		GtkWidget *l = gtk_label_new(NULL);
		gtk_label_set_markup(GTK_LABEL(l), mk);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
		gtk_container_add(GTK_CONTAINER(b), l);
		g_object_set_data(G_OBJECT(b), "msg", GSIZE_TO_POINTER((gsize)id));
		g_signal_connect(b, "clicked", G_CALLBACK(on_thread_pick), v);
		gtk_box_pack_start(GTK_BOX(v->thread_box), b, FALSE, FALSE, 0);
		g_free(mk);
		g_free(pv);
		g_free(who);
		g_free(d);
		msg_free(m);
	}
	gtk_widget_show_all(v->thread_box);
}

/* ---- Showing a message ---- */

static void render(Viewer *v, GBytes *raw)
{
	mime_free(v->parsed);
	v->parsed = mime_parse(raw);
	fill_header(v);
	gboolean is_html = FALSE;
	gboolean want_html = !setting_bool("prefer-plain", FALSE);
	const Part *p = mime_best_text(v->parsed, want_html, &is_html);
	char *text = p ? mime_part_text(p) : g_strdup("");
	gtk_widget_hide(v->banner);
	if (v->is_draft) {
		gtk_label_set_text(GTK_LABEL(v->banner_label), "This message is a draft.");
		gtk_button_set_label(GTK_BUTTON(v->banner_btn), "Edit");
		gtk_widget_show_all(v->banner);
	}
	if (is_html) {
		v->remote_ok = setting_bool("load-remote", FALSE);
		if (!v->remote_ok && html_has_remote(text) && !v->is_draft) {
			gtk_label_set_text(GTK_LABEL(v->banner_label), "This message contains remote content.");
			gtk_button_set_label(GTK_BUTTON(v->banner_btn), "Load Remote Content");
			gtk_widget_show_all(v->banner);
		}
		show_attachments(v, text);
		show_html(v, text);
	} else {
		show_attachments(v, NULL);
		show_text(v, text);
	}
	g_free(text);
}

static void show_one(Viewer *v, gint64 msg)
{
	msg_free(v->m);
	v->m = store_msg(ui_db, msg);
	v->msg = msg;
	mime_free(v->parsed);
	v->parsed = NULL;
	g_clear_pointer(&v->html, g_free);
	if (!v->m) {
		gtk_stack_set_visible_child_name(GTK_STACK(v->stack), "empty");
		v->msg = 0;
		return;
	}
	Folder *f = store_folder(ui_db, v->m->folder);
	v->is_draft = f && f->role == ROLE_DRAFTS;
	folder_free(f);
	gtk_stack_set_visible_child_name(GTK_STACK(v->stack), "message");
	gtk_widget_hide(v->details_grid);
	gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(v->details_btn))), "Details");
	fill_header(v);
	fill_thread(v);
	gtk_widget_hide(v->banner);
	GBytes *raw = store_body(ui_db, msg);
	if (raw) {
		render(v, raw);
		g_bytes_unref(raw);
	} else {
		gtk_widget_hide(gtk_widget_get_parent(v->attach_flow));
		gtk_label_set_text(GTK_LABEL(v->loading), "Loading…");
		gtk_stack_set_visible_child_name(GTK_STACK(v->body_stack), "loading");
		sync_fetch_body(account_of_msg(v->m), msg);
	}
}

void viewer_show(Viewer *v, gint64 msg, GArray *thread)
{
	if (v->thread)
		g_array_unref(v->thread);
	v->thread = thread ? g_array_ref(thread) : NULL;
	if (!msg) {
		v->msg = 0;
		msg_free(v->m);
		v->m = NULL;
		mime_free(v->parsed);
		v->parsed = NULL;
		gtk_label_set_text(GTK_LABEL(v->empty_label), "No Message Selected");
		gtk_stack_set_visible_child_name(GTK_STACK(v->stack), "empty");
		return;
	}
	show_one(v, msg);
}

void viewer_body_arrived(Viewer *v, gint64 msg, GBytes *raw, const char *error)
{
	if (msg != v->msg)
		return;
	if (!raw) {
		gtk_label_set_text(GTK_LABEL(v->loading), error ? error : "The message couldn’t be loaded.");
		return;
	}
	render(v, raw);
}

void viewer_restyle(Viewer *v)
{
	if (v->msg && v->parsed)
		render(v, v->parsed->raw);
}

Viewer *viewer_new(void)
{
	Viewer *v = g_new0(Viewer, 1);
	v->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(v->root, "viewer");
	v->stack = gtk_stack_new();
	gtk_box_pack_start(GTK_BOX(v->root), v->stack, TRUE, TRUE, 0);
	v->empty_label = gtk_label_new("No Message Selected");
	add_class(v->empty_label, "empty");
	GtkWidget *ebox = gtk_event_box_new();
	gtk_container_add(GTK_CONTAINER(ebox), v->empty_label);
	add_class(ebox, "viewer");
	gtk_stack_add_named(GTK_STACK(v->stack), ebox, "empty");

	GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_stack_add_named(GTK_STACK(v->stack), page, "message");
	v->thread_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(v->thread_box, "thread");
	gtk_box_pack_start(GTK_BOX(page), v->thread_box, FALSE, FALSE, 0);

	/* the header: name and date, subject, who it's to, the circle at the right */
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	add_class(head, "viewer-head");
	gtk_box_pack_start(GTK_BOX(page), head, FALSE, FALSE, 0);
	GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	gtk_box_pack_start(GTK_BOX(head), left, TRUE, TRUE, 0);
	GtkWidget *row1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	v->sender = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(v->sender), 0);
	gtk_label_set_ellipsize(GTK_LABEL(v->sender), PANGO_ELLIPSIZE_END);
	gtk_label_set_selectable(GTK_LABEL(v->sender), TRUE);
	add_class(v->sender, "sender");
	gtk_box_pack_start(GTK_BOX(row1), v->sender, TRUE, TRUE, 0);
	v->date = gtk_label_new("");
	add_class(v->date, "date");
	gtk_box_pack_end(GTK_BOX(row1), v->date, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(left), row1, FALSE, FALSE, 0);
	GtkWidget *row2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	v->subject = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(v->subject), 0);
	gtk_label_set_ellipsize(GTK_LABEL(v->subject), PANGO_ELLIPSIZE_END);
	gtk_label_set_selectable(GTK_LABEL(v->subject), TRUE);
	add_class(v->subject, "subject");
	gtk_box_pack_start(GTK_BOX(row2), v->subject, TRUE, TRUE, 0);
	v->details_btn = gtk_button_new_with_label("Details");
	add_class(v->details_btn, "details");
	gtk_widget_set_can_focus(v->details_btn, FALSE);
	g_signal_connect(v->details_btn, "clicked", G_CALLBACK(on_details), v);
	gtk_box_pack_end(GTK_BOX(row2), v->details_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(left), row2, FALSE, FALSE, 0);
	v->to_line = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(v->to_line), 0);
	gtk_label_set_ellipsize(GTK_LABEL(v->to_line), PANGO_ELLIPSIZE_END);
	add_class(v->to_line, "meta");
	gtk_box_pack_start(GTK_BOX(left), v->to_line, FALSE, FALSE, 0);
	v->details_grid = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(v->details_grid), 8);
	gtk_grid_set_row_spacing(GTK_GRID(v->details_grid), 2);
	gtk_widget_set_margin_top(v->details_grid, 6);
	gtk_box_pack_start(GTK_BOX(left), v->details_grid, FALSE, FALSE, 0);
	v->avatar = gtk_drawing_area_new();
	gtk_widget_set_size_request(v->avatar, 46, 46);
	gtk_widget_set_valign(v->avatar, GTK_ALIGN_START);
	g_signal_connect(v->avatar, "draw", G_CALLBACK(on_avatar), v);
	gtk_box_pack_end(GTK_BOX(head), v->avatar, FALSE, FALSE, 0);

	/* the banner: remote content, or a draft */
	v->banner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	add_class(v->banner, "banner");
	v->banner_label = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(v->banner_label), 0);
	gtk_box_pack_start(GTK_BOX(v->banner), v->banner_label, TRUE, TRUE, 0);
	v->banner_btn = gtk_button_new_with_label("Load Remote Content");
	g_signal_connect(v->banner_btn, "clicked", G_CALLBACK(on_load_remote), v);
	gtk_box_pack_end(GTK_BOX(v->banner), v->banner_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(page), v->banner, FALSE, FALSE, 0);

	/* the attachments */
	GtkWidget *awrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_margin_start(awrap, 22);
	gtk_widget_set_margin_end(awrap, 22);
	gtk_widget_set_margin_top(awrap, 6);
	v->attach_flow = gtk_flow_box_new();
	gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(v->attach_flow), GTK_SELECTION_NONE);
	gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(v->attach_flow), 6);
	gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(v->attach_flow), FALSE);
	gtk_box_pack_start(GTK_BOX(awrap), v->attach_flow, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(page), awrap, FALSE, FALSE, 0);

	/* the text */
	v->body_stack = gtk_stack_new();
	gtk_box_pack_start(GTK_BOX(page), v->body_stack, TRUE, TRUE, 0);
	v->text_view = gtk_text_view_new();
	add_class(v->text_view, "body");
	gtk_text_view_set_editable(GTK_TEXT_VIEW(v->text_view), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(v->text_view), FALSE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(v->text_view), GTK_WRAP_WORD_CHAR);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(v->text_view), 28);
	gtk_text_view_set_right_margin(GTK_TEXT_VIEW(v->text_view), 24);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(v->text_view), 14);
	gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(v->text_view), 2);
	v->buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(v->text_view));
	g_signal_connect(v->text_view, "button-release-event", G_CALLBACK(on_text_click), v);
	g_signal_connect(v->text_view, "motion-notify-event", G_CALLBACK(on_text_motion), v);
	GtkWidget *ts = gtk_scrolled_window_new(NULL, NULL);
	gtk_container_add(GTK_CONTAINER(ts), v->text_view);
	gtk_stack_add_named(GTK_STACK(v->body_stack), ts, "text");
	v->loading = gtk_label_new("Loading…");
	add_class(v->loading, "meta");
	gtk_label_set_line_wrap(GTK_LABEL(v->loading), TRUE);
	gtk_stack_add_named(GTK_STACK(v->body_stack), v->loading, "loading");
	gtk_widget_show_all(v->root);
	gtk_stack_set_visible_child_name(GTK_STACK(v->stack), "empty");
	return v;
}
