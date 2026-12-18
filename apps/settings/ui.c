/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ui.c: how a pane is laid out (settings.h), and System Settings' own look on top of
 * G4 Linux's GTK theme, in the modern layout: light grey all over, the theme's flat
 * toolbar (.g4-toolbar) along the top, Show All's bands of pictures, and panes laid out
 * as forms: each setting's name on the left, ending in a colon and lined up on the
 * right, its control beside it; checkboxes rather than switches. A pane whose groups
 * have headings shows them as tabs: a segmented control across the top of one lightly
 * sunken box, one group at a time (page_finish); a pane without headings has no box. */
#include "settings.h"

/* The width of the settings' names, before their controls. */
#define CAPTION_W 186

/* (in the theme's colours, g4_*: Light and Dark both) */
static const char *CSS =
	".g4s-window, .g4s-content, .g4s-content viewport, .g4s-home { background-color: @g4_window; }"
	".g4s-band { background-color: @g4_window; }"
	".g4s-band-alt { background-color: mix(@g4_window, @g4_text, 0.03); }"
	".g4s-home separator { background-color: @g4_separator; min-height: 1px; }"
	".g4s-account { font-size: 20px; font-weight: 500; color: @g4_text; }"
	".g4s-account-sub { font-size: 13px; color: @g4_text; }"
	".g4s-tile { background: none; border: none; box-shadow: none; padding: 2px 0; }"
	".g4s-tile label { font-size: 12px; color: @g4_text; }"
	".g4s-tile:active image { opacity: .7; }"
	".g4s-tile.g4s-dim { opacity: .28; }"
	".g4s-heading { font-weight: 600; color: @g4_text; }"
	".g4s-group { background-color: alpha(@g4_text, .035); border: 1px solid alpha(@g4_text, .11); border-radius: 6px; padding: 7px 0; }"
	/* (tabs: the box under a segmented control, which sits across its top edge) */
	".g4s-tabview { background-color: alpha(@g4_text, .035); border: 1px solid alpha(@g4_text, .11); border-radius: 6px; padding: 20px 0 8px; }"
	".g4s-tabview .g4s-group, .g4s-plain .g4s-group { background: none; border: none; border-radius: 0; padding: 2px 0; }"
	".g4s-plain > separator { margin: 8px 0; }"
	/* (a tab view's chosen tab is in the accent, where a toolbar's segments are grey) */
	".g4s-tabs.g4-segmented > button:checked, .g4s-tabs.g4-segmented > button:checked:backdrop, .g4s-tabs.g4-segmented > button:checked:hover {"
	"  background-color: @g4_accent; border-color: @g4_accent_border; }"
	".g4s-tabs.g4-segmented > button:checked + button { border-left-color: @g4_accent_border; }"
	".g4s-row { padding: 4px 14px; min-height: 24px; }"
	/* (the footer: the lock and its words at the left, "?" at the right) */
	".g4s-footer { padding: 2px 16px 10px 14px; }"
	".g4s-footer button.g4s-lock { padding: 2px; min-height: 0; min-width: 0; color: @g4_text_secondary; }"
	".g4s-lock-words { font-size: 12px; color: @g4_text_secondary; }"
	".g4s-footer button.g4s-help-button { min-width: 20px; min-height: 20px; padding: 0; border-radius: 11px; font-weight: 600; font-size: 13px; }"
	".g4s-help { font-size: 12px; }"
	"button.g4s-help-link { padding: 0; min-height: 0; } button.g4s-help-link label { color: @g4_link; font-size: 12px; }"
	".g4s-line { min-height: 0; background: none; }"
	".g4s-caption { color: @g4_text; }"
	".g4s-note { color: @g4_text_secondary; font-size: 12px; }"
	".g4s-ends { color: @g4_text_secondary; font-size: 11px; }"
	".g4s-big { font-size: 15px; font-weight: 600; }"
	".g4s-huge { font-size: 28px; font-weight: 300; }"
	".g4s-group flowbox, .g4s-group scrolledwindow, .g4s-group viewport { background-color: transparent; border: none; }"
	".g4s-group flowboxchild { padding: 5px; border-radius: 6px; }"
	".g4s-group flowboxchild:selected { background-color: @g4_accent; }"
	".g4s-group flowboxchild:selected label { color: #ffffff; }"
	".g4s-group flowboxchild label { font-size: 11px; }"
	".g4s-list { background-color: @g4_content; border: 1px solid @g4_border; }"
	".g4s-list row { padding: 5px 10px; }"
	".g4s-list row:selected .g4s-note { color: rgba(255,255,255,.85); }"
	".g4s-preview { background-color: #000000; }"
	".g4s-arrange { background-color: @g4_content; }"
	".linked.g4s-seg > button:checked { background-color: @g4_accent; border-color: @g4_accent_border; color: #ffffff; }"
	".linked.g4s-seg > button:checked label { color: #ffffff; }"
	".g4s-thumb, .g4s-swatch, .g4s-thumb:hover, .g4s-swatch:hover, .g4s-thumb:active, .g4s-swatch:active {"
	"  background: none; border: none; box-shadow: none; padding: 0; min-height: 0; min-width: 0; }";

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win. */
static void g4_colour_fallback(void)
{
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

void ui_init_css(void)
{
	g4_colour_fallback();
	GtkCssProvider *p = gtk_css_provider_new();
	gtk_css_provider_load_from_data(p, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(p);
}

static void add_class(GtkWidget *w, const char *c) { gtk_style_context_add_class(gtk_widget_get_style_context(w), c); }

GtkWidget *page_new(void)
{
	GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	return page;
}

GtkWidget *group_new(GtkWidget *page, const char *heading)
{
	if (heading) {
		GtkWidget *h = gtk_label_new(heading);
		gtk_label_set_xalign(GTK_LABEL(h), 0);
		add_class(h, "g4s-heading");
		gtk_widget_set_margin_top(h, 14);
		gtk_widget_set_margin_bottom(h, 5);
		gtk_widget_set_margin_start(h, 2);
		gtk_box_pack_start(GTK_BOX(page), h, FALSE, FALSE, 0);
	}
	GtkWidget *g = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(g, "g4s-group");
	if (!heading)
		gtk_widget_set_margin_top(g, 14);
	gtk_box_pack_start(GTK_BOX(page), g, FALSE, FALSE, 0);
	return g;
}

GtkWidget *group_add(GtkWidget *group, GtkWidget *child)
{
	/* (A line between rows: drawn as nothing in this look, kept for row_set_visible.) */
	if (g_object_get_data(G_OBJECT(group), "g4s-rows")) {
		GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
		add_class(line, "g4s-line");
		gtk_box_pack_start(GTK_BOX(group), line, FALSE, FALSE, 0);
		g_object_set_data(G_OBJECT(child), "g4s-line", line);
	}
	g_object_set_data(G_OBJECT(group), "g4s-rows", GINT_TO_POINTER(1));
	add_class(child, "g4s-row");
	gtk_box_pack_start(GTK_BOX(group), child, FALSE, FALSE, 0);
	return child;
}

void row_set_visible(GtkWidget *row, gboolean on)
{
	GtkWidget *line = g_object_get_data(G_OBJECT(row), "g4s-line");
	gtk_widget_set_no_show_all(row, TRUE);
	gtk_widget_set_visible(row, on);
	if (line) {
		gtk_widget_set_no_show_all(line, TRUE);
		gtk_widget_set_visible(line, on);
	}
	if (settings_window)
		settings_fit();
}

/* A form's row: "Name:" on the left, lined up on the right; the control beside it.
 * A checkbox carries its own words, in the controls' column. */
GtkWidget *group_row(GtkWidget *group, const char *label, GtkWidget *control)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	if (label && !control) {
		/* Words alone: across the row. */
		GtkWidget *l = gtk_label_new(label);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
		gtk_box_pack_start(GTK_BOX(row), l, TRUE, TRUE, 0);
		return group_add(group, row);
	}
	if (label && GTK_IS_CHECK_BUTTON(control) && !GTK_IS_RADIO_BUTTON(control) && !gtk_button_get_label(GTK_BUTTON(control))) {
		gtk_button_set_label(GTK_BUTTON(control), label);
		GtkWidget *child = gtk_bin_get_child(GTK_BIN(control));
		if (GTK_IS_LABEL(child))
			gtk_label_set_line_wrap(GTK_LABEL(child), TRUE);
		label = NULL;
	}
	g_autofree char *text = label ? g_strdup_printf("%s:", label) : g_strdup("");
	GtkWidget *cap = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(cap), 1);
	gtk_label_set_justify(GTK_LABEL(cap), GTK_JUSTIFY_RIGHT);
	gtk_label_set_line_wrap(GTK_LABEL(cap), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(cap), 24);
	gtk_widget_set_size_request(cap, CAPTION_W, -1);
	gtk_widget_set_valign(cap, GTK_ALIGN_CENTER);
	add_class(cap, "g4s-caption");
	gtk_box_pack_start(GTK_BOX(row), cap, FALSE, FALSE, 0);
	g_object_set_data(G_OBJECT(row), "label", cap);
	gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
	/* A slider (or anything that should stretch) takes the room; the rest sit at the
	 * start of the column, as the Mac's do. */
	gboolean wide = GTK_IS_BOX(control) || GTK_IS_SCALE(control) || GTK_IS_ENTRY(control);
	if (!wide)
		gtk_widget_set_halign(control, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(row), control, wide, TRUE, 0);
	return group_add(group, row);
}

GtkWidget *note_new(const char *text)
{
	GtkWidget *l = gtk_label_new(text);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(l), 70);
	add_class(l, "g4s-note");
	return l;
}

/* Words under a group, outside it, as the Mac puts its explanations. */
GtkWidget *row_note(GtkWidget *page, const char *text)
{
	GtkWidget *l = note_new(text);
	gtk_widget_set_margin_top(l, 6);
	gtk_widget_set_margin_start(l, 14 + CAPTION_W + 10);   /* under the controls, as the Mac puts them */
	gtk_widget_set_margin_end(l, 4);
	gtk_box_pack_start(GTK_BOX(page), l, FALSE, FALSE, 0);
	return l;
}

/* ---- Tabs: a pane's headed groups, one at a time ---- */

static gboolean is_heading(GtkWidget *w)
{
	return GTK_IS_LABEL(w) && gtk_style_context_has_class(gtk_widget_get_style_context(w), "g4s-heading");
}

/* A box a pane packs a headed group into, to show or hide it whole (Displays' Arrangement):
 * its heading, or NULL. */
static GtkWidget *holder_heading(GtkWidget *w)
{
	if (!GTK_IS_BOX(w) || gtk_style_context_has_class(gtk_widget_get_style_context(w), "g4s-group"))
		return NULL;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(w));
	GtkWidget *h = kids && is_heading(kids->data) ? kids->data : NULL;
	g_list_free(kids);
	return h;
}

/* w out of its box and into another, packed as it was. */
static void move_child(GtkWidget *w, GtkWidget *from, GtkWidget *to)
{
	gboolean expand, fill;
	guint pad;
	gtk_container_child_get(GTK_CONTAINER(from), w, "expand", &expand, "fill", &fill, "padding", &pad, NULL);
	g_object_ref(w);
	gtk_container_remove(GTK_CONTAINER(from), w);
	gtk_box_pack_start(GTK_BOX(to), w, expand, fill, pad);
	g_object_unref(w);
}

/* A tab's page follows its group: hidden (no such hardware), its tab goes too (the
 * stack switcher hides a button whose page is hidden). */
static void follow_visible(GtkWidget *group, GParamSpec *ps, gpointer tab)
{
	(void)ps;
	gtk_widget_set_visible(tab, gtk_widget_get_visible(group));
}

GtkWidget *page_finish(GtkWidget *page)
{
	GList *kids = gtk_container_get_children(GTK_CONTAINER(page));
	int headed = 0;
	for (GList *l = kids; l; l = l->next)
		headed += is_heading(l->data) || holder_heading(l->data);
	if (headed < 2) {
		/* No tabs: no box either, as the Mac's General pane; hairlines between groups. */
		if (!headed) {
			gtk_style_context_add_class(gtk_widget_get_style_context(page), "g4s-plain");
			int at = 0;
			for (GList *l = kids; l; l = l->next, at++)
				if (at && gtk_style_context_has_class(gtk_widget_get_style_context(l->data), "g4s-group")) {
					GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
					gtk_box_pack_start(GTK_BOX(page), sep, FALSE, FALSE, 0);
					gtk_box_reorder_child(GTK_BOX(page), sep, at++);
				}
		}
		g_list_free(kids);
		return page;
	}
	/* What comes before the first heading stays above the tabs, in the page; each heading
	 * and what follows it (its group, the words under it) becomes a tab. */
	GtkWidget *stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
	gtk_stack_set_homogeneous(GTK_STACK(stack), TRUE);   /* (one height for every tab, as on the Mac) */
	GtkWidget *tab = NULL;
	for (GList *l = kids; l; l = l->next) {
		GtkWidget *w = l->data, *h;
		if (is_heading(w)) {
			tab = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
			gtk_stack_add_titled(GTK_STACK(stack), tab, gtk_label_get_text(GTK_LABEL(w)), gtk_label_get_text(GTK_LABEL(w)));
			gtk_widget_destroy(w);
		} else if ((h = holder_heading(w))) {
			/* (Its own box, shown and hidden whole by the pane: the tab's page itself.) */
			g_object_ref(w);
			gtk_container_remove(GTK_CONTAINER(page), w);
			gtk_stack_add_titled(GTK_STACK(stack), w, gtk_label_get_text(GTK_LABEL(h)), gtk_label_get_text(GTK_LABEL(h)));
			g_object_unref(w);
			gtk_widget_set_no_show_all(h, TRUE);
			gtk_widget_hide(h);
			tab = NULL;
		} else if (tab) {
			gboolean first = !gtk_container_get_children(GTK_CONTAINER(tab));
			move_child(w, page, tab);
			if (first && gtk_style_context_has_class(gtk_widget_get_style_context(w), "g4s-group"))
				g_signal_connect(w, "notify::visible", G_CALLBACK(follow_visible), tab);
		}
	}
	g_list_free(kids);
	GtkWidget *view = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(view, "g4s-tabview");
	gtk_widget_set_margin_top(view, 11);   /* (half the switcher's height: it sits across the top edge) */
	gtk_box_pack_start(GTK_BOX(view), stack, FALSE, FALSE, 0);
	GtkWidget *tabs = gtk_stack_switcher_new();
	gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(tabs), GTK_STACK(stack));
	add_class(tabs, "g4-segmented");
	add_class(tabs, "g4s-tabs");
	gtk_widget_set_halign(tabs, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(tabs, GTK_ALIGN_START);
	GtkWidget *over = gtk_overlay_new();
	gtk_container_add(GTK_CONTAINER(over), view);
	gtk_overlay_add_overlay(GTK_OVERLAY(over), tabs);
	gtk_widget_set_margin_top(over, 14);
	gtk_box_pack_start(GTK_BOX(page), over, FALSE, FALSE, 0);
	return page;
}

/* An on-or-off setting: a checkbox, whose words group_row gives it. */
GtkWidget *switch_new(gboolean on, GCallback toggled, gpointer data)
{
	GtkWidget *s = gtk_check_button_new();
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(s), on);
	if (toggled)
		g_signal_connect(s, "notify::active", toggled, data);
	return s;
}

GtkWidget *slider_new(double min, double max, double step, const char *lo, const char *hi, GtkWidget **scale)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min, max, step);
	gtk_scale_set_draw_value(GTK_SCALE(s), FALSE);
	gtk_widget_set_size_request(s, 230, -1);
	gtk_box_pack_start(GTK_BOX(box), s, FALSE, FALSE, 0);
	if (lo || hi) {
		GtkWidget *ends = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
		GtkWidget *a = gtk_label_new(lo ? lo : ""), *b = gtk_label_new(hi ? hi : "");
		add_class(a, "g4s-ends");
		add_class(b, "g4s-ends");
		gtk_box_pack_start(GTK_BOX(ends), a, FALSE, FALSE, 0);
		gtk_box_pack_end(GTK_BOX(ends), b, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), ends, FALSE, FALSE, 0);
	}
	*scale = s;
	return box;
}

GtkWidget *combo_new(const char *const *labels, int active, GCallback changed, gpointer data)
{
	GtkWidget *c = gtk_combo_box_text_new();
	for (const char *const *l = labels; *l; l++)
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c), *l);
	gtk_combo_box_set_active(GTK_COMBO_BOX(c), active);
	if (changed)
		g_signal_connect(c, "changed", changed, data);
	return c;
}

void block_signals(GtkWidget *w, gpointer func, gboolean block)
{
	if (block)
		g_signal_handlers_block_matched(w, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, func, NULL);
	else
		g_signal_handlers_unblock_matched(w, G_SIGNAL_MATCH_FUNC, 0, 0, NULL, func, NULL);
}

void message(const char *title, const char *detail)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(settings_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_WARNING, GTK_BUTTONS_OK, "%s", title);
	if (detail)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
	gtk_window_set_title(GTK_WINDOW(d), "System Settings");
	gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
}

gboolean confirm(const char *title, const char *detail, const char *yes)
{
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(settings_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
					      GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE, "%s", title);
	if (detail)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
	gtk_dialog_add_button(GTK_DIALOG(d), "Cancel", GTK_RESPONSE_CANCEL);
	GtkWidget *b = gtk_dialog_add_button(GTK_DIALOG(d), yes, GTK_RESPONSE_OK);
	add_class(b, "suggested-action");
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	gtk_window_set_title(GTK_WINDOW(d), "System Settings");
	gboolean ok = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK;
	gtk_widget_destroy(d);
	return ok;
}
