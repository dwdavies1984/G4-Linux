/* SPDX-License-Identifier: GPL-2.0-or-later */
/* web.c: Mail's HTML view (web.h), WebKit's: a module of its own, g4-mail-web.so, loaded
 * the first time an HTML message is shown. JavaScript off (page scripts never run), a
 * private, forgetful web context, and a content filter that blocks everything from the
 * network until Load Remote Content for that message; pictures sent inside it (cid:)
 * shown; links open in the browser, never in the message. */
#include "web.h"
#include <gmodule.h>
#include <string.h>
#include <webkit2/webkit2.h>

struct MailWeb {
	WebKitWebView *web;
	WebKitUserContentManager *ucm;
	WebKitUserContentFilter *filter;
	gboolean failed;
	char *html;
	gboolean remote_ok;
	GtkStack *stack;
	MailWebHooks hooks;
	gpointer viewer;
};

/* (WebKit's content rules take no "a|b": a rule for each way out) */
static const char *BLOCK_REMOTE =
	"[{\"trigger\":{\"url-filter\":\"^https?:\"},\"action\":{\"type\":\"block\"}},"
	"{\"trigger\":{\"url-filter\":\"^wss?:\"},\"action\":{\"type\":\"block\"}},"
	"{\"trigger\":{\"url-filter\":\"^ftp:\"},\"action\":{\"type\":\"block\"}},"
	"{\"trigger\":{\"url-filter\":\"^file:\"},\"action\":{\"type\":\"block\"}}]";

static void load(MailWeb *w);

static void on_filter_saved(GObject *src, GAsyncResult *res, gpointer u)
{
	MailWeb *w = u;
	GError *e = NULL;
	w->filter = webkit_user_content_filter_store_save_finish(WEBKIT_USER_CONTENT_FILTER_STORE(src), res, &e);
	if (!w->filter) {
		/* without the filter, no HTML: the text instead */
		g_printerr("g4-mail: the remote-content filter wouldn't compile: %s\n", e ? e->message : "?");
		g_clear_error(&e);
		w->failed = TRUE;
	}
	if (w->html)
		load(w);
}

static void on_cid(WebKitURISchemeRequest *rq, gpointer u)
{
	MailWeb *w = u;
	const char *path = webkit_uri_scheme_request_get_path(rq);
	char *cid = path ? g_uri_unescape_string(path, NULL) : NULL, *mime = NULL;
	GBytes *b = cid ? w->hooks.picture(w->viewer, cid, &mime) : NULL;
	g_free(cid);
	if (!b) {
		GError *e = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "no such picture");
		webkit_uri_scheme_request_finish_error(rq, e);
		g_error_free(e);
		return;
	}
	GInputStream *s = g_memory_input_stream_new_from_bytes(b);
	webkit_uri_scheme_request_finish(rq, s, (gint64)g_bytes_get_size(b), mime);
	g_free(mime);
	g_object_unref(s);
	g_bytes_unref(b);
}

static gboolean on_decide(WebKitWebView *v, WebKitPolicyDecision *d, WebKitPolicyDecisionType type, gpointer u)
{
	MailWeb *w = u;
	if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION || type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
		WebKitNavigationAction *na = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(d));
		const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(na));
		WebKitNavigationType nt = webkit_navigation_action_get_navigation_type(na);
		if (nt == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED || type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
			/* links open outside, in the browser (or a new message for mailto:) */
			if (uri && (g_str_has_prefix(uri, "http://") || g_str_has_prefix(uri, "https://") || g_str_has_prefix(uri, "mailto:")))
				w->hooks.open(GTK_WIDGET(v), uri);
			webkit_policy_decision_ignore(d);
			return TRUE;
		}
		/* the message itself loads; nothing else (meta refresh, forms) goes anywhere */
		if (uri && (!strcmp(uri, "about:blank") || g_str_has_prefix(uri, "about:")))
			webkit_policy_decision_use(d);
		else
			webkit_policy_decision_ignore(d);
		return TRUE;
	}
	return FALSE;
}

static gboolean on_context_menu(WebKitWebView *w, WebKitContextMenu *m, GdkEvent *e, WebKitHitTestResult *h, gpointer u)
{
	(void)w;
	(void)e;
	(void)h;
	(void)u;
	/* only copying: no "open in this view", no reloading, no inspector */
	GList *items = g_list_copy(webkit_context_menu_get_items(m));
	for (GList *l = items; l; l = l->next) {
		WebKitContextMenuAction a = webkit_context_menu_item_get_stock_action(l->data);
		if (a != WEBKIT_CONTEXT_MENU_ACTION_COPY && a != WEBKIT_CONTEXT_MENU_ACTION_COPY_LINK_TO_CLIPBOARD &&
		    a != WEBKIT_CONTEXT_MENU_ACTION_COPY_IMAGE_TO_CLIPBOARD && a != WEBKIT_CONTEXT_MENU_ACTION_SELECT_ALL)
			webkit_context_menu_remove(m, l->data);
	}
	g_list_free(items);
	return webkit_context_menu_get_n_items(m) == 0;
}

static MailWeb *create(GtkStack *stack, const MailWebHooks *hooks, gpointer viewer)
{
	MailWeb *w = g_new0(MailWeb, 1);
	w->stack = stack;
	w->hooks = *hooks;
	w->viewer = viewer;
	WebKitWebsiteDataManager *dm = webkit_website_data_manager_new_ephemeral();
	WebKitWebContext *ctx = webkit_web_context_new_with_website_data_manager(dm);
	g_object_unref(dm);
	/* the web process in a sandbox (bubblewrap), as the browser's is */
	char *bw = g_find_program_in_path("bwrap");
	if (bw && !g_getenv("G4_MAIL_NO_SANDBOX"))
		webkit_web_context_set_sandbox_enabled(ctx, TRUE);
	g_free(bw);
	webkit_web_context_set_cache_model(ctx, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);
	webkit_web_context_register_uri_scheme(ctx, "cid", on_cid, w, NULL);
	w->ucm = webkit_user_content_manager_new();
	w->web = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "web-context", ctx, "user-content-manager", w->ucm, NULL));
	g_object_unref(ctx);
	WebKitSettings *s = webkit_web_view_get_settings(w->web);
	webkit_settings_set_enable_javascript(s, FALSE);
	webkit_settings_set_enable_javascript_markup(s, FALSE);
	webkit_settings_set_javascript_can_open_windows_automatically(s, FALSE);
	webkit_settings_set_enable_webgl(s, FALSE);
	webkit_settings_set_enable_media(s, FALSE);
	webkit_settings_set_enable_html5_database(s, FALSE);
	webkit_settings_set_enable_html5_local_storage(s, FALSE);
	webkit_settings_set_enable_page_cache(s, FALSE);
	webkit_settings_set_enable_developer_extras(s, FALSE);
	webkit_settings_set_allow_file_access_from_file_urls(s, FALSE);
	webkit_settings_set_allow_universal_access_from_file_urls(s, FALSE);
	webkit_settings_set_hardware_acceleration_policy(s, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
	webkit_settings_set_default_font_family(s, "Inter");
	webkit_settings_set_default_font_size(s, 14);
	g_signal_connect(w->web, "decide-policy", G_CALLBACK(on_decide), w);
	g_signal_connect(w->web, "context-menu", G_CALLBACK(on_context_menu), w);
	gtk_stack_add_named(stack, GTK_WIDGET(w->web), "html");
	gtk_widget_show(GTK_WIDGET(w->web));
	char *dir = g_build_filename(g_get_user_cache_dir(), "g4linux", "mail", "filters", NULL);
	g_mkdir_with_parents(dir, 0700);
	WebKitUserContentFilterStore *st = webkit_user_content_filter_store_new(dir);
	GBytes *json = g_bytes_new_static(BLOCK_REMOTE, strlen(BLOCK_REMOTE));
	webkit_user_content_filter_store_save(st, "g4mail-block-remote-2", json, NULL, on_filter_saved, w);
	g_bytes_unref(json);
	g_object_unref(st);
	g_free(dir);
	return w;
}

static void load(MailWeb *w)
{
	if (!w->filter && !w->failed)
		return;    /* when the filter's ready */
	if (w->failed) {
		w->hooks.fallback(w->viewer);
		return;
	}
	webkit_user_content_manager_remove_all_filters(w->ucm);
	if (!w->remote_ok)
		webkit_user_content_manager_add_filter(w->ucm, w->filter);
	webkit_web_view_load_html(w->web, w->html, "about:blank");
	gtk_stack_set_visible_child_name(w->stack, "html");
}

static void api_load(MailWeb *w, const char *html, gboolean remote_ok)
{
	char *copy = g_strdup(html);
	g_free(w->html);
	w->html = copy;
	w->remote_ok = remote_ok;
	load(w);
}

G_MODULE_EXPORT const MailWebApi mail_web_api = {create, api_load};
