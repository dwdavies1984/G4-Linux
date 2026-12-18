/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Calendar's window, laid out as Catalina's: a toolbar (Calendars, +, Day Week Month Year,
 * search), the calendars down the side with a little month under them, and the view
 * with its title ("December 2026") and the arrows and Today beside it. */
#include "cal.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"

#include <string.h>

GtkApplication *cal_app;
GtkWidget *main_window;
gint64 view_date;
Occ selected;
gboolean want_editor;

static GtkWidget *side, *cal_list, *mini, *status_label, *status_spin;
static GtkWidget *title, *subtitle, *stack, *grid, *month, *year, *results, *results_list;
static GtkWidget *view_btn[VIEW_COUNT], *search, *cal_toggle;
static gboolean dark, setting_view;
static Calendar *current_cal;            /* the sidebar's selected calendar: new events go there */
static guint search_id, tick_id, sync_timer;
static gint64 last_day;                 /* today, as last drawn (to notice midnight) */

/* ---- Colours ---- */

gboolean is_dark(void)
{
	return dark;
}

static void update_dark(void)
{
	GdkRGBA bg;
	GtkStyleContext *sc = gtk_widget_get_style_context(main_window);
	if (!gtk_style_context_lookup_color(sc, "theme_bg_color", &bg))
		bg = (GdkRGBA){1, 1, 1, 1};
	dark = 0.299 * bg.red + 0.587 * bg.green + 0.114 * bg.blue < 0.5;
}

void color_rgb(guint32 c, double *r, double *g, double *b)
{
	*r = ((c >> 16) & 0xff) / 255.0;
	*g = ((c >> 8) & 0xff) / 255.0;
	*b = (c & 0xff) / 255.0;
}

const Palette *palette_now(void)
{
	static const Palette light = {
		.bg = {1, 1, 1}, .fg = {0.11, 0.11, 0.12}, .dim = {0.56, 0.56, 0.58},
		.line = {0.90, 0.90, 0.91}, .strong_line = {0.80, 0.80, 0.82}, .weekend = {0.965, 0.965, 0.97},
		.today = {1, 0.23, 0.19}, .gutter_text = {0.56, 0.56, 0.58}, .now = {1, 0.23, 0.19},
	};
	static const Palette darkp = {
		.bg = {0.12, 0.12, 0.13}, .fg = {0.93, 0.93, 0.95}, .dim = {0.60, 0.60, 0.63},
		.line = {0.22, 0.22, 0.24}, .strong_line = {0.32, 0.32, 0.34}, .weekend = {0.145, 0.145, 0.155},
		.today = {1, 0.27, 0.23}, .gutter_text = {0.60, 0.60, 0.63}, .now = {1, 0.27, 0.23},
	};
	return dark ? &darkp : &light;
}

/* ---- The title and the views ---- */

static void update_title(void)
{
	int y, m, d;
	ymd(view_date, &y, &m, &d);
	g_autofree char *mk = NULL;
	g_autofree char *sub = NULL;
	switch (settings.view) {
	case VIEW_DAY:
		mk = g_markup_printf_escaped("<b>%d %s</b> %d", d, month_name(m), y);
		sub = g_strdup(day_name(weekday(view_date)));
		break;
	case VIEW_WEEK:
	case VIEW_MONTH:
		mk = g_markup_printf_escaped("<b>%s</b> %d", month_name(m), y);
		if (settings.view == VIEW_WEEK && settings.week_numbers)
			sub = g_strdup_printf("Week %d", iso_week(view_date));
		break;
	default:
		mk = g_markup_printf_escaped("<b>%d</b>", y);
		break;
	}
	gtk_label_set_markup(GTK_LABEL(title), mk);
	gtk_label_set_text(GTK_LABEL(subtitle), sub ? sub : "");
	gtk_widget_set_visible(subtitle, sub != NULL);
	g_autofree char *wt = g_strdup_printf("Calendar");
	gtk_window_set_title(GTK_WINDOW(main_window), wt);
}

static void show_view(void)
{
	switch (settings.view) {
	case VIEW_DAY:
		grid_set(grid, day_floor(view_date), 1);
		gtk_stack_set_visible_child(GTK_STACK(stack), grid);
		break;
	case VIEW_WEEK: {
		gint64 ws = week_start_of(view_date);
		if (settings.days == 5) {
			/* Monday to Friday. */
			int back = (weekday(ws) + 6) % 7;
			ws = add_days(ws, -back);
		}
		grid_set(grid, ws, settings.days);
		gtk_stack_set_visible_child(GTK_STACK(stack), grid);
		break;
	}
	case VIEW_MONTH:
		month_set(month, view_date);
		gtk_stack_set_visible_child(GTK_STACK(stack), month);
		break;
	default: {
		int y, m, d;
		ymd(view_date, &y, &m, &d);
		year_set(year, y);
		gtk_stack_set_visible_child(GTK_STACK(stack), year);
		break;
	}
	}
	mini_set(mini, view_date);
	update_title();
}

void window_refresh(void)
{
	if (!main_window)
		return;
	if (gtk_stack_get_visible_child(GTK_STACK(stack)) != results)
		show_view();
	gtk_widget_queue_draw(mini);
}

static void menus_update(void);

void window_go(gint64 day, ViewKind v)
{
	view_date = day;
	if (v != settings.view) {
		settings.view = v;
		setting_view = TRUE;
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(view_btn[v]), TRUE);
		setting_view = FALSE;
	}
	if (gtk_stack_get_visible_child(GTK_STACK(stack)) == results)
		gtk_entry_set_text(GTK_ENTRY(search), "");
	show_view();
	if (v == VIEW_DAY || v == VIEW_WEEK)
		grid_scroll_to_hour(grid, -1);
	menus_update();
}

void window_select(const Occ *o)
{
	if (o)
		selected = *o;
	else
		memset(&selected, 0, sizeof selected);
	gtk_widget_queue_draw(stack);
	menus_update();
}

static void step(int dir)
{
	switch (settings.view) {
	case VIEW_DAY: view_date = add_days(day_floor(view_date), dir); break;
	case VIEW_WEEK: view_date = add_days(day_floor(view_date), 7 * dir); break;
	case VIEW_MONTH: {
		int y, m, d;
		ymd(view_date, &y, &m, &d);
		view_date = day_start(y, m + dir, 1);
		break;
	}
	default: {
		int y, m, d;
		ymd(view_date, &y, &m, &d);
		view_date = day_start(y + dir, m, 1);
		break;
	}
	}
	window_select(NULL);
	show_view();
}

static gint64 now_s(void)
{
	return g_get_real_time() / G_USEC_PER_SEC;
}

static void on_prev(GtkButton *b, gpointer u) { (void)b; (void)u; step(-1); }
static void on_next(GtkButton *b, gpointer u) { (void)b; (void)u; step(1); }
static void on_today(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	window_go(day_floor(now_s()), settings.view);
	grid_scroll_to_hour(grid, -2);
}

static void on_view(GtkToggleButton *b, gpointer u)
{
	if (!gtk_toggle_button_get_active(b) || setting_view)
		return;
	settings.view = GPOINTER_TO_INT(u);
	window_select(NULL);
	show_view();
	if (settings.view <= VIEW_WEEK)
		grid_scroll_to_hour(grid, -1);
}

/* ---- The sidebar ---- */

/* The sidebar heading a calendar comes under (a copy: free it). */
static char *group_name(Calendar *c)
{
	if (c->birthdays)
		return g_strdup("Other");
	if (!c->account)
		return g_strdup("On My Mac");
	g_autoptr(GPtrArray) accs = accounts_load();
	Account *a = account_find(accs, c->account);
	return g_strdup(a ? a->name : "Account");
}

static void side_header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	Calendar *c = g_object_get_data(G_OBJECT(row), "cal");
	Calendar *p = before ? g_object_get_data(G_OBJECT(before), "cal") : NULL;
	g_autofree char *g = group_name(c);
	g_autofree char *pg = p ? group_name(p) : NULL;
	if (pg && !strcmp(pg, g)) {
		gtk_list_box_row_set_header(row, NULL);
		return;
	}
	GtkWidget *h = gtk_list_box_row_get_header(row);
	if (!h || strcmp(gtk_label_get_text(GTK_LABEL(h)), g)) {
		h = gtk_label_new(g);
		gtk_label_set_xalign(GTK_LABEL(h), 0);
		gtk_style_context_add_class(gtk_widget_get_style_context(h), "heading");
		gtk_list_box_row_set_header(row, h);
	}
}

/* The coloured tick box, as Catalina's. */
static gboolean draw_tick(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	Calendar *c = g_object_get_data(G_OBJECT(w), "cal");
	double r, g, b;
	color_rgb(c->color, &r, &g, &b);
	double x = 1.5, y = 1.5, s = 13, rad = 3;
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + s - rad, y + rad, rad, -G_PI / 2, 0);
	cairo_arc(cr, x + s - rad, y + s - rad, rad, 0, G_PI / 2);
	cairo_arc(cr, x + rad, y + s - rad, rad, G_PI / 2, G_PI);
	cairo_arc(cr, x + rad, y + rad, rad, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
	if (c->visible) {
		cairo_set_source_rgb(cr, r, g, b);
		cairo_fill_preserve(cr);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.15);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_set_line_width(cr, 1.8);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
		cairo_move_to(cr, x + 3.3, y + 6.8);
		cairo_line_to(cr, x + 5.6, y + 9.4);
		cairo_line_to(cr, x + 9.9, y + 3.8);
		cairo_stroke(cr);
	} else {
		cairo_set_source_rgb(cr, r, g, b);
		cairo_set_line_width(cr, 1.4);
		cairo_stroke(cr);
	}
	return TRUE;
}

static gboolean on_tick(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 1)
		return FALSE;
	Calendar *c = g_object_get_data(G_OBJECT(w), "cal");
	c->visible = !c->visible;
	if (c->visible)
		g_hash_table_remove(settings.hidden, c->id);
	else
		g_hash_table_add(settings.hidden, g_strdup(c->id));
	if (c->birthdays)
		settings.birthdays = c->visible;
	settings_save();
	gtk_widget_queue_draw(w);
	if (selected.ev && selected.ev->cal == c)
		window_select(NULL);
	window_refresh();
	return TRUE;
}

static void cal_info(Calendar *c);
static void cal_delete(Calendar *c);

static void on_info_item(GtkMenuItem *i, gpointer u) { (void)i; cal_info(u); }
static void on_delete_item(GtkMenuItem *i, gpointer u) { (void)i; cal_delete(u); }
static void on_export_item(GtkMenuItem *i, gpointer u) { (void)i; export_dialog(GTK_WINDOW(main_window), u); }
static void on_refresh_item(GtkMenuItem *i, gpointer u) { (void)i; (void)u; window_sync(TRUE); }

static gboolean on_row_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	Calendar *c = g_object_get_data(G_OBJECT(w), "cal");
	if (e->type == GDK_2BUTTON_PRESS && e->button == 1 && !c->birthdays) {
		cal_info(c);
		return TRUE;
	}
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	gtk_list_box_select_row(GTK_LIST_BOX(cal_list), GTK_LIST_BOX_ROW(w));
	GtkWidget *menu = gtk_menu_new();
	GtkWidget *i;
	if (!c->birthdays) {
		i = gtk_menu_item_new_with_label("Get Info");
		g_signal_connect(i, "activate", G_CALLBACK(on_info_item), c);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	}
	i = gtk_menu_item_new_with_label("Export…");
	g_signal_connect(i, "activate", G_CALLBACK(on_export_item), c);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	if (c->account) {
		i = gtk_menu_item_new_with_label("Refresh");
		g_signal_connect(i, "activate", G_CALLBACK(on_refresh_item), c);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	}
	if (!c->birthdays && !c->readonly) {
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
		i = gtk_menu_item_new_with_label("Delete");
		g_signal_connect(i, "activate", G_CALLBACK(on_delete_item), c);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	}
	gtk_widget_show_all(menu);
	gtk_menu_attach_to_widget(GTK_MENU(menu), w, NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)e);
	return TRUE;
}

static void on_cal_selected(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb; (void)u;
	current_cal = row ? g_object_get_data(G_OBJECT(row), "cal") : NULL;
}

void window_reload_calendars(void)
{
	if (!cal_list)
		return;
	g_autofree char *keep = current_cal ? g_strdup(current_cal->id) : NULL;
	current_cal = NULL;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(cal_list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		GtkWidget *row = gtk_list_box_row_new();
		g_object_set_data(G_OBJECT(row), "cal", c);
		GtkWidget *ev = gtk_event_box_new();
		g_object_set_data(G_OBJECT(ev), "cal", c);
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		GtkWidget *tick = gtk_drawing_area_new();
		gtk_widget_set_size_request(tick, 16, 16);
		gtk_widget_set_valign(tick, GTK_ALIGN_CENTER);
		g_object_set_data(G_OBJECT(tick), "cal", c);
		g_signal_connect(tick, "draw", G_CALLBACK(draw_tick), NULL);
		GtkWidget *tick_ev = gtk_event_box_new();
		g_object_set_data(G_OBJECT(tick_ev), "cal", c);
		gtk_container_add(GTK_CONTAINER(tick_ev), tick);
		g_signal_connect_swapped(tick_ev, "button-press-event", G_CALLBACK(on_tick), tick);
		gtk_box_pack_start(GTK_BOX(box), tick_ev, FALSE, FALSE, 0);
		GtkWidget *l = gtk_label_new(c->name);
		gtk_label_set_xalign(GTK_LABEL(l), 0);
		gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
		gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
		if (c->account && c->readonly) {
			GtkWidget *ro = gtk_label_new("read only");
			gtk_style_context_add_class(gtk_widget_get_style_context(ro), "dim-label");
			gtk_box_pack_end(GTK_BOX(box), ro, FALSE, FALSE, 0);
		}
		gtk_container_add(GTK_CONTAINER(ev), box);
		gtk_container_add(GTK_CONTAINER(row), ev);
		g_signal_connect_swapped(ev, "button-press-event", G_CALLBACK(on_row_press), row);
		g_object_set_data(G_OBJECT(row), "cal", c);
		gtk_widget_show_all(row);
		gtk_container_add(GTK_CONTAINER(cal_list), row);
		if (keep && !strcmp(keep, c->id)) {
			gtk_list_box_select_row(GTK_LIST_BOX(cal_list), GTK_LIST_BOX_ROW(row));
			current_cal = c;
		}
	}
	gtk_list_box_invalidate_headers(GTK_LIST_BOX(cal_list));
}

/* ---- Calendars: new, info, delete ---- */

static GtkWidget *colour_combo(guint32 now)
{
	GtkWidget *combo = gtk_combo_box_text_new();
	int active = -1;
	for (int i = 0; i < 7; i++) {
		gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), palette_names[i]);
		if (palette[i] == now)
			active = i;
	}
	gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), "Other…");
	gtk_combo_box_set_active(GTK_COMBO_BOX(combo), active >= 0 ? active : 7);
	return combo;
}

static guint32 colour_chosen(GtkWidget *combo, guint32 fallback, GtkWindow *parent)
{
	int i = gtk_combo_box_get_active(GTK_COMBO_BOX(combo));
	if (i >= 0 && i < 7)
		return palette[i];
	GtkWidget *cc = gtk_color_chooser_dialog_new("Colour", parent);
	GdkRGBA rgba = {((fallback >> 16) & 0xff) / 255.0, ((fallback >> 8) & 0xff) / 255.0, (fallback & 0xff) / 255.0, 1};
	gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(cc), &rgba);
	gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(cc), FALSE);
	if (gtk_dialog_run(GTK_DIALOG(cc)) == GTK_RESPONSE_OK) {
		gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(cc), &rgba);
		fallback = ((guint32)(rgba.red * 255) << 16) | ((guint32)(rgba.green * 255) << 8) | (guint32)(rgba.blue * 255);
	}
	gtk_widget_destroy(cc);
	return fallback;
}

/* A dialog with a name, a colour and (for new calendars) where it's kept. */
static gboolean cal_dialog(const char *heading, const char *ok, char **name, guint32 *color, char **account)
{
	GtkWidget *d = gtk_dialog_new_with_buttons(heading, GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, ok, GTK_RESPONSE_OK, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 16);
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 8);
	gtk_grid_set_column_spacing(GTK_GRID(g), 10);
	GtkWidget *e = gtk_entry_new();
	gtk_entry_set_text(GTK_ENTRY(e), *name ? *name : "");
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_entry_set_width_chars(GTK_ENTRY(e), 26);
	GtkWidget *l = gtk_label_new("Name:");
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	gtk_grid_attach(GTK_GRID(g), l, 0, 0, 1, 1);
	gtk_grid_attach(GTK_GRID(g), e, 1, 0, 1, 1);
	GtkWidget *col = colour_combo(*color);
	l = gtk_label_new("Colour:");
	gtk_label_set_xalign(GTK_LABEL(l), 1);
	gtk_grid_attach(GTK_GRID(g), l, 0, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), col, 1, 1, 1, 1);
	GtkWidget *where = NULL;
	g_autoptr(GPtrArray) accs = NULL;
	if (account) {
		accs = accounts_load();
		where = gtk_combo_box_text_new();
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(where), "", "On My Mac");
		for (guint i = 0; i < accs->len; i++) {
			Account *a = accs->pdata[i];
			if (a->calendars && *a->caldav)
				gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(where), a->id, a->name);
		}
		gtk_combo_box_set_active_id(GTK_COMBO_BOX(where), current_cal && current_cal->account ? current_cal->account : "");
		l = gtk_label_new("Kept in:");
		gtk_label_set_xalign(GTK_LABEL(l), 1);
		gtk_grid_attach(GTK_GRID(g), l, 0, 2, 1, 1);
		gtk_grid_attach(GTK_GRID(g), where, 1, 2, 1, 1);
	}
	gtk_box_pack_start(GTK_BOX(area), g, FALSE, FALSE, 0);
	gtk_widget_show_all(area);
	gboolean done = FALSE;
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
		const char *n = gtk_entry_get_text(GTK_ENTRY(e));
		if (*n) {
			g_free(*name);
			*name = g_strdup(n);
			*color = colour_chosen(col, *color, GTK_WINDOW(d));
			if (account) {
				const char *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(where));
				*account = id && *id ? g_strdup(id) : NULL;
			}
			done = TRUE;
		}
	}
	gtk_widget_destroy(d);
	return done;
}

static void new_calendar(void)
{
	g_autofree char *name = g_strdup("Untitled");
	guint32 color = palette[g_random_int_range(0, 7)];
	g_autofree char *account = NULL;
	if (!cal_dialog("New Calendar", "Make", &name, &color, &account))
		return;
	g_autofree char *root = vdir_root(DAV_CALDAV);
	g_autofree char *hex = color_hex(color);
	GError *err = NULL;
	g_autofree char *dir = vdir_create(root, account, name, hex, &err);
	if (!dir) {
		window_status(err->message, TRUE);
		g_error_free(err);
		return;
	}
	store_rescan();
	store_watch(NULL);
	window_reload_calendars();
	if (account)
		window_sync(FALSE);
}

static void cal_info(Calendar *c)
{
	if (!c || c->birthdays)
		return;
	g_autofree char *name = g_strdup(c->name);
	guint32 color = c->color;
	if (!cal_dialog("Calendar", "OK", &name, &color, NULL))
		return;
	g_autofree char *hex = color_hex(color);
	GError *err = NULL;
	if (!vdir_set_name(c->dir, name, hex, &err)) {
		window_status(err->message, TRUE);
		g_error_free(err);
		return;
	}
	g_free(c->name);
	c->name = g_steal_pointer(&name);
	c->color = color;
	window_reload_calendars();
	window_refresh();
	if (c->account)
		window_sync(FALSE);
}

static void cal_delete(Calendar *c)
{
	if (!c || c->birthdays || c->readonly)
		return;
	GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(main_window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
					      "Delete the calendar “%s”?", c->name);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), c->account ?
		"It and its %u events are deleted from the server too, and from your other devices." :
		"It and its %u events are deleted. This can't be undone.", c->events->len);
	gtk_dialog_add_button(GTK_DIALOG(m), "Cancel", GTK_RESPONSE_CANCEL);
	GtkWidget *del = gtk_dialog_add_button(GTK_DIALOG(m), "Delete", GTK_RESPONSE_ACCEPT);
	gtk_style_context_add_class(gtk_widget_get_style_context(del), "destructive-action");
	int r = gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
	if (r != GTK_RESPONSE_ACCEPT)
		return;
	gboolean synced = c->account != NULL;
	GError *err = NULL;
	if (!vdir_delete(c->dir, &err)) {
		window_status(err->message, TRUE);
		g_error_free(err);
		return;
	}
	store_rescan();
	window_reload_calendars();
	window_refresh();
	if (synced)
		window_sync(FALSE);
}

/* ---- Sync ---- */

static SyncTarget target;

static void synced(SyncResult *r, gpointer u)
{
	(void)u;
	gtk_spinner_stop(GTK_SPINNER(status_spin));
	gtk_widget_hide(status_spin);
	gboolean any = r->removed->len > 0;
	for (guint i = 0; i < r->changed->len; i++) {
		if (!store_find_dir(r->changed->pdata[i]))
			any = TRUE;             /* a calendar new from the server */
		else
			store_reload_dir(r->changed->pdata[i]);
	}
	if (any || r->changed->len) {
		store_rescan();
		store_watch(NULL);
		window_reload_calendars();
	}
	window_refresh();
	if (g_hash_table_size(r->errors)) {
		GString *s = g_string_new("");
		GHashTableIter it;
		gpointer k, v;
		g_hash_table_iter_init(&it, r->errors);
		while (g_hash_table_iter_next(&it, &k, &v))
			g_string_append_printf(s, "%s%s", s->len ? "\n" : "", (char *)v);
		window_status(s->str, TRUE);
		g_string_free(s, TRUE);
	} else {
		g_autofree char *t = fmt_time(now_s());
		g_autofree char *msg = g_strdup_printf("Updated at %s", t);
		g_autoptr(GPtrArray) accs = accounts_load();
		gboolean have = FALSE;
		for (guint i = 0; i < accs->len; i++)
			have |= ((Account *)accs->pdata[i])->calendars;
		window_status(have ? msg : "", FALSE);
	}
}

void window_sync(gboolean force)
{
	g_autoptr(GPtrArray) accs = accounts_load();
	gboolean any = FALSE;
	for (guint i = 0; i < accs->len; i++)
		any |= ((Account *)accs->pdata[i])->calendars;
	if (!any)
		return;
	gtk_widget_show(status_spin);
	gtk_spinner_start(GTK_SPINNER(status_spin));
	gtk_label_set_text(GTK_LABEL(status_label), "Updating…");
	gtk_style_context_remove_class(gtk_widget_get_style_context(status_label), "error");
	gtk_widget_set_tooltip_text(status_label, NULL);
	sync_start(&target, NULL, force, synced, NULL);
}

/* In the background: every account's interval, unless the daemon is doing it. */
static gboolean sync_tick(gpointer u)
{
	(void)u;
	static gint64 last;
	gint64 now = now_s();
	g_autoptr(GPtrArray) accs = accounts_load();
	int every = 0;
	for (guint i = 0; i < accs->len; i++) {
		Account *a = accs->pdata[i];
		if (a->calendars && a->refresh && (!every || a->refresh < every))
			every = a->refresh;
	}
	if (every && now - last >= every * 60 && !daemon_running()) {
		last = now;
		window_sync(FALSE);
	}
	return G_SOURCE_CONTINUE;
}

void window_status(const char *msg, gboolean error)
{
	if (!status_label)
		return;
	/* The first line in the sidebar; all of it in the tooltip. */
	g_autofree char *first = g_strndup(msg, strcspn(msg, "\n"));
	gtk_label_set_text(GTK_LABEL(status_label), first);
	gtk_widget_set_tooltip_text(status_label, *msg ? msg : NULL);
	GtkStyleContext *sc = gtk_widget_get_style_context(status_label);
	if (error)
		gtk_style_context_add_class(sc, "error");
	else
		gtk_style_context_remove_class(sc, "error");
}

/* ---- Search ---- */

static gboolean contains(const char *hay, const char *needle)
{
	if (!hay)
		return FALSE;
	g_autofree char *h = g_utf8_casefold(hay, -1);
	return strstr(h, needle) != NULL;
}

static gint by_start(gconstpointer a, gconstpointer b)
{
	const Occ *x = a, *y = b;
	return x->start < y->start ? -1 : x->start > y->start;
}

static void on_result(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb; (void)u;
	if (!row)
		return;
	Occ *o = g_object_get_data(G_OBJECT(row), "occ");
	Occ copy = *o;
	gtk_entry_set_text(GTK_ENTRY(search), "");
	window_go(day_floor(copy.start), VIEW_DAY);
	window_select(&copy);
	if (!copy.allday)
		grid_scroll_to_hour(grid, minute_of_day(copy.start) / 60.0 - 1);
}

static gboolean draw_dot(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	Calendar *c = g_object_get_data(G_OBJECT(w), "cal");
	double r, g, b;
	color_rgb(c->color, &r, &g, &b);
	cairo_set_source_rgb(cr, r, g, b);
	cairo_arc(cr, 5, gtk_widget_get_allocated_height(w) / 2.0, 4, 0, 2 * G_PI);
	cairo_fill(cr);
	return TRUE;
}

static gboolean run_search(gpointer u)
{
	(void)u;
	search_id = 0;
	const char *text = gtk_entry_get_text(GTK_ENTRY(search));
	GList *kids = gtk_container_get_children(GTK_CONTAINER(results_list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	if (!*text) {
		show_view();
		return G_SOURCE_REMOVE;
	}
	g_autofree char *needle = g_utf8_casefold(text, -1);
	g_autoptr(GArray) hits = g_array_new(FALSE, TRUE, sizeof(Occ));
	gint64 now = now_s();
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (!c->visible)
			continue;
		for (guint k = 0; k < c->events->len; k++) {
			Event *e = c->events->pdata[k];
			if (!contains(e->summary, needle) && !contains(e->location, needle) && !contains(e->notes, needle))
				continue;
			Occ o = {.ev = e, .start = e->start, .end = e->end, .summary = e->summary, .location = e->location, .allday = e->allday};
			if (e->recurs || c->birthdays) {
				/* The next time it happens (or the last, if it's over). */
				g_autoptr(GArray) occ = g_array_new(FALSE, TRUE, sizeof(Occ));
				event_occurrences(e, day_floor(now), add_days(day_floor(now), 400), occ);
				if (occ->len) {
					g_array_sort(occ, by_start);
					o = g_array_index(occ, Occ, 0);
				}
			}
			g_array_append_val(hits, o);
		}
	}
	g_array_sort(hits, by_start);
	for (guint i = 0; i < hits->len && i < 400; i++) {
		Occ *o = &g_array_index(hits, Occ, i);
		GtkWidget *row = gtk_list_box_row_new();
		Occ *keep = g_new(Occ, 1);
		*keep = *o;
		g_object_set_data_full(G_OBJECT(row), "occ", keep, g_free);
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		gtk_container_set_border_width(GTK_CONTAINER(box), 6);
		GtkWidget *dot = gtk_drawing_area_new();
		gtk_widget_set_size_request(dot, 10, -1);
		g_object_set_data(G_OBJECT(dot), "cal", o->ev->cal);
		g_signal_connect(dot, "draw", G_CALLBACK(draw_dot), NULL);
		gtk_box_pack_start(GTK_BOX(box), dot, FALSE, FALSE, 0);
		GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
		GtkWidget *t = gtk_label_new(NULL);
		g_autofree char *mk = g_markup_printf_escaped("<b>%s</b>", o->summary ? o->summary : "Untitled");
		gtk_label_set_markup(GTK_LABEL(t), mk);
		gtk_label_set_xalign(GTK_LABEL(t), 0);
		gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_END);
		g_autofree char *when = fmt_span(o->start, o->end, o->allday);
		g_autofree char *line = o->location ? g_strdup_printf("%s  ·  %s", when, o->location) : g_strdup(when);
		GtkWidget *s = gtk_label_new(line);
		gtk_label_set_xalign(GTK_LABEL(s), 0);
		gtk_label_set_ellipsize(GTK_LABEL(s), PANGO_ELLIPSIZE_END);
		gtk_style_context_add_class(gtk_widget_get_style_context(s), "dim-label");
		gtk_box_pack_start(GTK_BOX(v), t, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(v), s, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), v, TRUE, TRUE, 0);
		gtk_container_add(GTK_CONTAINER(row), box);
		gtk_widget_show_all(row);
		gtk_container_add(GTK_CONTAINER(results_list), row);
	}
	if (!hits->len) {
		GtkWidget *row = gtk_list_box_row_new();
		GtkWidget *l = gtk_label_new("No events found");
		gtk_style_context_add_class(gtk_widget_get_style_context(l), "dim-label");
		gtk_widget_set_margin_top(l, 30);
		gtk_container_add(GTK_CONTAINER(row), l);
		gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
		gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
		gtk_widget_show_all(row);
		gtk_container_add(GTK_CONTAINER(results_list), row);
	}
	g_autofree char *mk = g_markup_printf_escaped("<b>%u</b> found", hits->len);
	gtk_label_set_markup(GTK_LABEL(title), mk);
	gtk_widget_hide(subtitle);
	gtk_stack_set_visible_child(GTK_STACK(stack), results);
	return G_SOURCE_REMOVE;
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)e; (void)u;
	if (search_id)
		g_source_remove(search_id);
	search_id = g_timeout_add(180, run_search, NULL);
}

/* ---- New events, and the menu ---- */

void window_new_event(void)
{
	Calendar *c = calendar_writable(current_cal) ? current_cal : store_default_calendar();
	if (!c) {
		window_status("There's no calendar to add to.", TRUE);
		return;
	}
	gint64 now = now_s();
	gint64 day = settings.view == VIEW_DAY || settings.view == VIEW_WEEK ? day_floor(view_date) : day_floor(now);
	if (day_floor(now) == day || settings.view == VIEW_WEEK) {
		/* The next hour, today (or on this week's same weekday). */
		if (settings.view == VIEW_WEEK)
			day = day_floor(now) >= week_start_of(view_date) && day_floor(now) < add_days(week_start_of(view_date), 7) ? day_floor(now) : week_start_of(view_date);
	}
	int mins = day == day_floor(now) ? (minute_of_day(now) / 60 + 1) * 60 : settings.day_start * 60 + 60;
	if (mins > 23 * 60)
		mins = 23 * 60;
	gint64 start = day_at(day, mins);
	Event *e = event_new(c, start, start + 3600, FALSE, "New Event");
	if (!e)
		return;
	if (settings.view == VIEW_YEAR || settings.view == VIEW_MONTH)
		window_go(day, VIEW_DAY);
	else
		window_refresh();
	Occ o = {.ev = e, .start = e->start, .end = e->end, .summary = e->summary, .allday = FALSE};
	window_select(&o);
	grid_scroll_to_hour(grid, mins / 60.0 - 1);
	window_show_event(e->uid, e->start);
}

void window_show_event(const char *uid, gint64 when)
{
	Event *e = event_find_uid(uid);
	if (!e)
		return;
	gint64 day = day_floor(when ? when : e->start);
	if (settings.view == VIEW_YEAR || settings.view == VIEW_MONTH ||
	    !(settings.view == VIEW_DAY ? day == day_floor(view_date)
					: day >= week_start_of(view_date) && day < add_days(week_start_of(view_date), 7)))
		window_go(day, settings.view == VIEW_WEEK ? VIEW_WEEK : VIEW_DAY);
	g_autoptr(GArray) occ = store_range(day, add_days(day, 1), TRUE);
	for (guint i = 0; i < occ->len; i++) {
		Occ *o = &g_array_index(occ, Occ, i);
		if (o->ev == e && (!when || o->start == when || occ->len == 1)) {
			window_select(o);
			if (!o->allday)
				grid_scroll_to_hour(grid, minute_of_day(o->start) / 60.0 - 1);
			/* The popover, once the view has drawn it where it is. */
			want_editor = TRUE;
			gtk_widget_queue_draw(stack);
			return;
		}
	}
}

static void act_new_event(GtkMenuItem *i, gpointer u) { (void)i; (void)u; window_new_event(); }
static void act_new_cal(GtkMenuItem *i, gpointer u) { (void)i; (void)u; new_calendar(); }
static void act_import(GtkMenuItem *i, gpointer u) { (void)i; (void)u; import_dialog(GTK_WINDOW(main_window), NULL); }
static void act_export(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	export_dialog(GTK_WINDOW(main_window), current_cal ? current_cal : store_default_calendar());
}
static void act_refresh(GtkMenuItem *i, gpointer u) { (void)i; (void)u; window_sync(TRUE); }
static void act_today(GtkMenuItem *i, gpointer u) { (void)i; (void)u; on_today(NULL, NULL); }
static void act_prefs(GtkMenuItem *i, gpointer u) { (void)i; prefs_open(GTK_WINDOW(main_window), GPOINTER_TO_INT(u)); }
static void act_quit(GtkMenuItem *i, gpointer u) { (void)i; (void)u; gtk_widget_destroy(main_window); }

static void go_to_date(void)
{
	GtkWidget *d = gtk_dialog_new_with_buttons("Go to Date", GTK_WINDOW(main_window), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "Show", GTK_RESPONSE_OK, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 14);
	GtkWidget *e = gtk_entry_new();
	g_autofree char *now = fmt_date_short(view_date);
	gtk_entry_set_text(GTK_ENTRY(e), now);
	gtk_entry_set_activates_default(GTK_ENTRY(e), TRUE);
	gtk_box_pack_start(GTK_BOX(area), e, FALSE, FALSE, 0);
	gtk_widget_show_all(area);
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
		int y, m, dd;
		if (parse_date(gtk_entry_get_text(GTK_ENTRY(e)), &y, &m, &dd))
			window_go(day_start(y, m, dd), settings.view == VIEW_YEAR ? VIEW_DAY : settings.view);
	}
	gtk_widget_destroy(d);
}

static void act_goto(GtkMenuItem *i, gpointer u) { (void)i; (void)u; go_to_date(); }

static void act_about(GtkMenuItem *i, gpointer u)
{
	(void)i; (void)u;
	gtk_show_about_dialog(GTK_WINDOW(main_window), "program-name", "Calendar", "version", CAL_VERSION,
			      "comments", "G4 Linux's calendar: local, or kept in step with iCloud, Fastmail and other CalDAV servers.",
			      "logo-icon-name", "g4-calendar", "license-type", GTK_LICENSE_GPL_2_0,
			      "website", "https://g4linux.com", NULL);
}

static GtkWidget *menu_item(GtkWidget *menu, const char *label, guint key, GdkModifierType mods, GCallback cb, gpointer u)
{
	GtkWidget *i = gtk_menu_item_new_with_label(label);
	if (key) {
		GtkWidget *l = gtk_bin_get_child(GTK_BIN(i));
		gtk_accel_label_set_accel(GTK_ACCEL_LABEL(l), key, mods);
	}
	if (cb)
		g_signal_connect(i, "activate", cb, u);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	return i;
}

static void menu_line(GtkWidget *menu)
{
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
}

static GtkWidget *make_menu(void)
{
	GtkWidget *m = gtk_menu_new();
	menu_item(m, "New Event", GDK_KEY_n, GDK_CONTROL_MASK, G_CALLBACK(act_new_event), NULL);
	menu_item(m, "New Calendar…", GDK_KEY_n, GDK_CONTROL_MASK | GDK_SHIFT_MASK, G_CALLBACK(act_new_cal), NULL);
	menu_line(m);
	menu_item(m, "Import…", GDK_KEY_o, GDK_CONTROL_MASK, G_CALLBACK(act_import), NULL);
	menu_item(m, "Export Calendar…", 0, 0, G_CALLBACK(act_export), NULL);
	menu_line(m);
	menu_item(m, "Refresh Calendars", GDK_KEY_r, GDK_CONTROL_MASK, G_CALLBACK(act_refresh), NULL);
	menu_item(m, "Go to Today", GDK_KEY_t, GDK_CONTROL_MASK, G_CALLBACK(act_today), NULL);
	menu_item(m, "Go to Date…", GDK_KEY_t, GDK_CONTROL_MASK | GDK_SHIFT_MASK, G_CALLBACK(act_goto), NULL);
	menu_line(m);
	menu_item(m, "Settings…", GDK_KEY_comma, GDK_CONTROL_MASK, G_CALLBACK(act_prefs), GINT_TO_POINTER(0));
	menu_item(m, "Accounts…", 0, 0, G_CALLBACK(act_prefs), GINT_TO_POINTER(1));
	menu_line(m);
	menu_item(m, "About Calendar", 0, 0, G_CALLBACK(act_about), NULL);
	menu_item(m, "Quit Calendar", GDK_KEY_q, GDK_CONTROL_MASK, G_CALLBACK(act_quit), NULL);
	gtk_widget_show_all(m);
	return m;
}

/* ---- Keys: Control, or Command (Super), as on the Mac ---- */

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	GdkModifierType m = e->state;
	gboolean cmd = (m & (GDK_SUPER_MASK | GDK_MOD4_MASK | GDK_CONTROL_MASK)) != 0;
	gboolean shift = (m & GDK_SHIFT_MASK) != 0;
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(main_window));
	gboolean typing = focus && GTK_IS_ENTRY(focus);
	guint k = gdk_keyval_to_lower(e->keyval);
	if (cmd && !(m & GDK_MOD1_MASK)) {
		switch (k) {
		case GDK_KEY_1: case GDK_KEY_2: case GDK_KEY_3: case GDK_KEY_4:
			window_go(view_date, (ViewKind)(k - GDK_KEY_1));
			return TRUE;
		case GDK_KEY_n:
			if (shift)
				new_calendar();
			else
				window_new_event();
			return TRUE;
		case GDK_KEY_t:
			if (shift)
				go_to_date();
			else
				on_today(NULL, NULL);
			return TRUE;
		case GDK_KEY_r: window_sync(TRUE); return TRUE;
		case GDK_KEY_f: gtk_widget_grab_focus(search); return TRUE;
		case GDK_KEY_o: import_dialog(GTK_WINDOW(main_window), NULL); return TRUE;
		case GDK_KEY_comma: prefs_open(GTK_WINDOW(main_window), 0); return TRUE;
		case GDK_KEY_q: case GDK_KEY_w: gtk_widget_destroy(main_window); return TRUE;
		case GDK_KEY_z:
			if (typing)
				return FALSE;
			if (undo_last()) {
				window_select(NULL);
				window_refresh();
				window_sync(FALSE);
			}
			return TRUE;
		case GDK_KEY_Left: step(-1); return TRUE;
		case GDK_KEY_Right: step(1); return TRUE;
		case GDK_KEY_e:
			if (selected.ev) {
				want_editor = TRUE;
				gtk_widget_queue_draw(stack);
			}
			return TRUE;
		}
		return FALSE;
	}
	if (typing)
		return FALSE;
	if ((k == GDK_KEY_Delete || k == GDK_KEY_BackSpace) && selected.ev) {
		Occ o = selected;
		if (delete_occ(GTK_WINDOW(main_window), &o)) {
			window_select(NULL);
			window_refresh();
			window_sync(FALSE);
		}
		return TRUE;
	}
	if (k == GDK_KEY_Escape && selected.ev) {
		window_select(NULL);
		return TRUE;
	}
	if ((k == GDK_KEY_Return || k == GDK_KEY_KP_Enter) && selected.ev) {
		want_editor = TRUE;
		gtk_widget_queue_draw(stack);
		return TRUE;
	}
	if (k == GDK_KEY_Page_Up || k == GDK_KEY_Page_Down) {
		step(k == GDK_KEY_Page_Up ? -1 : 1);
		return TRUE;
	}
	return FALSE;
}

/* ---- The menu bar's menus (g4menu.h): each item an action of Calendar's ---- */

static void a_about(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; act_about(NULL, NULL); }
static void a_prefs(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; prefs_open(GTK_WINDOW(main_window), 0); }
static void a_accounts(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; prefs_open(GTK_WINDOW(main_window), 1); }
static void a_quit(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; if (main_window) gtk_widget_destroy(main_window); }
static void a_new_event(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; window_new_event(); }
static void a_new_cal(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; new_calendar(); }
static void a_import(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; import_dialog(GTK_WINDOW(main_window), NULL); }
static void a_export(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; act_export(NULL, NULL); }
static void a_find(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(search); }
static void a_today(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_today(NULL, NULL); }
static void a_goto(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; go_to_date(); }
static void a_previous(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; step(-1); }
static void a_next(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; step(1); }
static void a_refresh(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; window_sync(TRUE); }

static void a_view(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	int k = g_variant_get_int32(v);
	if (k >= 0 && k < VIEW_COUNT)
		window_go(view_date, (ViewKind)k);
}

/* Undo, Delete and Edit Event: as Command-Z, Delete and Command-E do */
static void a_undo(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a; (void)v; (void)u;
	if (undo_last()) {
		window_select(NULL);
		window_refresh();
		window_sync(FALSE);
	}
}

static void a_delete(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a; (void)v; (void)u;
	Occ o = selected;
	if (selected.ev && delete_occ(GTK_WINDOW(main_window), &o)) {
		window_select(NULL);
		window_refresh();
		window_sync(FALSE);
	}
}

static void a_edit(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a; (void)v; (void)u;
	if (selected.ev) {
		want_editor = TRUE;
		gtk_widget_queue_draw(stack);
	}
}

static const GActionEntry actions[] = {
	{"about", a_about, NULL, NULL, NULL, {0}}, {"preferences", a_prefs, NULL, NULL, NULL, {0}},
	{"accounts", a_accounts, NULL, NULL, NULL, {0}}, {"quit", a_quit, NULL, NULL, NULL, {0}},
	{"new-event", a_new_event, NULL, NULL, NULL, {0}}, {"new-calendar", a_new_cal, NULL, NULL, NULL, {0}},
	{"import", a_import, NULL, NULL, NULL, {0}}, {"export", a_export, NULL, NULL, NULL, {0}},
	{"close", a_quit, NULL, NULL, NULL, {0}},
	{"undo", a_undo, NULL, NULL, NULL, {0}}, {"delete", a_delete, NULL, NULL, NULL, {0}},
	{"edit-event", a_edit, NULL, NULL, NULL, {0}}, {"find", a_find, NULL, NULL, NULL, {0}},
	{"view", NULL, "i", "2", a_view, {0}},
	{"today", a_today, NULL, NULL, NULL, {0}}, {"go-to-date", a_goto, NULL, NULL, NULL, {0}},
	{"previous", a_previous, NULL, NULL, NULL, {0}}, {"next", a_next, NULL, NULL, NULL, {0}},
	{"refresh", a_refresh, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Calendar", NULL, NULL},
	{"About Calendar", "app.about", NULL}, {"-", NULL, NULL},
	{"Preferences…", "app.preferences", "<Primary>comma"}, {"Accounts…", "app.accounts", NULL}, {"-", NULL, NULL},
	{"Hide Calendar", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Calendar", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Event", "app.new-event", "<Primary>n"}, {"New Calendar…", "app.new-calendar", "<Primary><Shift>n"},
	{"-", NULL, NULL}, {"Import…", "app.import", "<Primary>o"}, {"Export Calendar…", "app.export", NULL},
	{"-", NULL, NULL}, {"Close", "app.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Undo", "app.undo", "<Primary>z"}, {"-", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Delete", "app.delete", NULL}, {"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL},
	{"Edit Event", "app.edit-event", "<Primary>e"}, {"-", NULL, NULL}, {"Find", "app.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"by Day", "app.view(0)", "<Primary>1"}, {"by Week", "app.view(1)", "<Primary>2"},
	{"by Month", "app.view(2)", "<Primary>3"}, {"by Year", "app.view(3)", "<Primary>4"}, {"-", NULL, NULL},
	{"Go to Today", "app.today", "<Primary>t"}, {"Go to Date…", "app.go-to-date", "<Primary><Shift>t"},
	{"-", NULL, NULL}, {"Previous", "app.previous", "<Primary>Left"}, {"Next", "app.next", "<Primary>Right"},
	{"-", NULL, NULL}, {"Refresh Calendars", "app.refresh", "<Primary>r"},
};

/* The menus as the window is: its view, and what an event chosen allows */
static void menus_update(void)
{
	GActionMap *m = G_ACTION_MAP(cal_app);
	GAction *a;
	if ((a = g_action_map_lookup_action(m, "view")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(settings.view));
	if ((a = g_action_map_lookup_action(m, "delete")))
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), selected.ev != NULL);
	if ((a = g_action_map_lookup_action(m, "edit-event")))
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), selected.ev != NULL);
}

static void menus_install(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_action_map_add_action_entries(G_ACTION_MAP(cal_app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(cal_app, menu, G_N_ELEMENTS(menu));
}

/* ---- The window ---- */

static const char CSS[] =
	".g4cal .g4toolbar { padding: 6px 10px; background: shade(@theme_bg_color, 0.97); border-bottom: 1px solid alpha(@theme_fg_color, 0.14); }"
	".g4cal .g4toolbar button { padding: 2px 12px; min-height: 20px; }"
	".g4cal .views button { padding: 2px 16px; border-radius: 0; }"
	".g4cal .views button:first-child { border-radius: 6px 0 0 6px; }"
	".g4cal .views button:last-child { border-radius: 0 6px 6px 0; }"
	".g4cal .views button:checked { background: alpha(@theme_fg_color, 0.62); color: @theme_base_color; border-color: alpha(@theme_fg_color, 0.62); }"
	".g4cal .views button:checked label { color: @theme_base_color; }"
	".g4cal .sidebar, .g4cal .sidebar list, .g4cal .sidebar viewport { background: mix(@theme_bg_color, @theme_fg_color, 0.055); }"
	".g4cal .sidebar { border-right: 1px solid alpha(@theme_fg_color, 0.12); }"
	".g4cal .sidebar row { padding: 3px 10px 3px 16px; background: none; outline: none; box-shadow: none; }"
	".g4cal .sidebar row:selected { background: alpha(@theme_fg_color, 0.13); }"
	".g4cal .sidebar row:selected label { color: @theme_fg_color; }"
	".g4cal .sidebar .heading { font-size: 11px; font-weight: 700; color: alpha(@theme_fg_color, 0.48); padding: 10px 12px 3px; }"
	".g4cal .sidebar .status { font-size: 11px; color: alpha(@theme_fg_color, 0.55); padding: 2px 12px; }"
	".g4cal .sidebar .status.error { color: #d70015; }"
	".g4cal .sidebar .mini { border-top: 1px solid alpha(@theme_fg_color, 0.10); }"
	".g4cal .main { background: @theme_base_color; }"
	".g4cal .title { font-size: 24px; color: @theme_fg_color; }"
	".g4cal .subtitle { font-size: 13px; color: alpha(@theme_fg_color, 0.55); }"
	".g4cal .nav button { padding: 1px 10px; min-height: 20px; }"
	".g4cal .results row { border-bottom: 1px solid alpha(@theme_fg_color, 0.08); }"
	".g4cal popover.editor { padding: 0; }"
	".g4cal popover.editor .title-entry { font-size: 17px; font-weight: 600; }"
	".g4cal popover.editor entry.plain { border-color: transparent; background: transparent; box-shadow: none; }"
	".g4cal popover.editor entry.plain:focus { border-color: alpha(@theme_selected_bg_color, 0.6); background: @theme_base_color; }"
	".g4cal popover.editor .section { border-top: 1px solid alpha(@theme_fg_color, 0.10); padding: 8px 14px; }"
	".g4cal popover.editor .key { color: alpha(@theme_fg_color, 0.55); }"
	".g4cal popover.editor textview, .g4cal popover.editor textview text { background: transparent; }"
	".g4cal .error { color: #d70015; }";

static void on_style(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	update_dark();
	gtk_widget_queue_draw(stack);
	gtk_widget_queue_draw(mini);
}

static void on_toggle_side(GtkToggleButton *b, gpointer u)
{
	(void)u;
	settings.sidebar = gtk_toggle_button_get_active(b);
	gtk_widget_set_visible(side, settings.sidebar);
}

static void on_plus(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	window_new_event();
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	int ww, hh;
	gtk_window_get_size(GTK_WINDOW(w), &ww, &hh);
	settings.width = ww;
	settings.height = hh;
	settings_save();
	return FALSE;
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)w; (void)u;
	editor_close();
	if (tick_id)
		g_source_remove(tick_id);
	if (sync_timer)
		g_source_remove(sync_timer);
	tick_id = sync_timer = 0;
	store_flush();
	main_window = NULL;
}

/* Each minute, on the minute: the red line for now moves (drawn again only if it is on
 * the screen: the whole grid is drawn for it, a sixth of a second on a G4), and at
 * midnight "today" does. (Every 30 s, whatever was shown, it cost 0.6% of a G4's
 * processor with Calendar open and nothing happening.) */
static gboolean minute_tick(gpointer u);

static void minute_next(void)
{
	gint64 us = g_get_real_time() % (60 * G_USEC_PER_SEC);
	tick_id = g_timeout_add((guint)((60 * G_USEC_PER_SEC - us) / 1000) + 200, minute_tick, NULL);
}

static gboolean minute_tick(gpointer u)
{
	(void)u;
	gint64 today = day_floor(now_s());
	if (today != last_day) {
		last_day = today;
		window_refresh();
	} else if (grid_now_visible(grid)) {
		gtk_widget_queue_draw(grid);
	}
	minute_next();
	return G_SOURCE_REMOVE;
}

static void store_changed(void)
{
	window_reload_calendars();
	window_refresh();
}

static void loaded(gpointer u)
{
	(void)u;
	window_refresh();
	if (*gtk_entry_get_text(GTK_ENTRY(search)))
		run_search(NULL);
}

static GtkWidget *tool_button(const char *label, const char *tip)
{
	GtkWidget *b = gtk_button_new_with_label(label);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_can_focus(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	return b;
}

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

void window_new(void)
{
	if (main_window) {
		gtk_window_present(GTK_WINDOW(main_window));
		return;
	}
	target = (SyncTarget){.kind = DAV_CALDAV, .component = "VEVENT", .root = vdir_root(DAV_CALDAV)};
	g4_colour_fallback();
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(css);

	menus_install();
	main_window = gtk_application_window_new(cal_app);
	gtk_window_set_title(GTK_WINDOW(main_window), "Calendar");
	gtk_window_set_icon_name(GTK_WINDOW(main_window), "g4-calendar");
	gtk_window_set_default_size(GTK_WINDOW(main_window), settings.width, settings.height);
	gtk_style_context_add_class(gtk_widget_get_style_context(main_window), "g4cal");
	g_signal_connect(main_window, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(main_window, "delete-event", G_CALLBACK(on_delete), NULL);
	g_signal_connect(main_window, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(main_window, "style-updated", G_CALLBACK(on_style), NULL);

	GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(main_window), outer);

	/* The toolbar. */
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_style_context_add_class(gtk_widget_get_style_context(bar), "g4toolbar");
	cal_toggle = gtk_toggle_button_new_with_label("Calendars");
	gtk_widget_set_tooltip_text(cal_toggle, "Show or hide the calendar list");
	gtk_widget_set_can_focus(cal_toggle, FALSE);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cal_toggle), settings.sidebar);
	g_signal_connect(cal_toggle, "toggled", G_CALLBACK(on_toggle_side), NULL);
	gtk_box_pack_start(GTK_BOX(bar), cal_toggle, FALSE, FALSE, 0);
	GtkWidget *plus = tool_button("+", "New event");
	g_signal_connect(plus, "clicked", G_CALLBACK(on_plus), NULL);
	gtk_box_pack_start(GTK_BOX(bar), plus, FALSE, FALSE, 0);
	GtkWidget *views = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(views), "linked");
	gtk_style_context_add_class(gtk_widget_get_style_context(views), "views");
	static const char *const names[VIEW_COUNT] = {"Day", "Week", "Month", "Year"};
	GSList *group = NULL;
	for (int i = 0; i < VIEW_COUNT; i++) {
		view_btn[i] = gtk_radio_button_new_with_label(group, names[i]);
		group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(view_btn[i]));
		gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(view_btn[i]), FALSE);
		gtk_widget_set_can_focus(view_btn[i], FALSE);
		gtk_box_pack_start(GTK_BOX(views), view_btn[i], FALSE, FALSE, 0);
	}
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(view_btn[settings.view]), TRUE);
	for (int i = 0; i < VIEW_COUNT; i++)
		g_signal_connect(view_btn[i], "toggled", G_CALLBACK(on_view), GINT_TO_POINTER(i));
	gtk_box_set_center_widget(GTK_BOX(bar), views);
	GtkWidget *mb = gtk_menu_button_new();
	gtk_button_set_image(GTK_BUTTON(mb), gtk_image_new_from_icon_name("open-menu-symbolic", GTK_ICON_SIZE_MENU));
	gtk_widget_set_tooltip_text(mb, "More");
	gtk_widget_set_can_focus(mb, FALSE);
	gtk_widget_set_valign(mb, GTK_ALIGN_CENTER);
	gtk_menu_button_set_popup(GTK_MENU_BUTTON(mb), make_menu());
	gtk_box_pack_end(GTK_BOX(bar), mb, FALSE, FALSE, 0);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(search), 18);
	gtk_widget_set_valign(search, GTK_ALIGN_CENTER);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_end(GTK_BOX(bar), search, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(outer), bar, FALSE, FALSE, 0);

	GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_pack_start(GTK_BOX(outer), body, TRUE, TRUE, 0);

	/* The sidebar. */
	side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(side), "sidebar");
	gtk_widget_set_size_request(side, 196, -1);
	cal_list = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(cal_list), side_header, NULL, NULL);
	g_signal_connect(cal_list, "row-selected", G_CALLBACK(on_cal_selected), NULL);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(sw), cal_list);
	gtk_box_pack_start(GTK_BOX(side), sw, TRUE, TRUE, 0);
	GtkWidget *st = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	status_spin = gtk_spinner_new();
	gtk_widget_set_margin_start(status_spin, 12);
	status_label = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(status_label), 0);
	gtk_label_set_ellipsize(GTK_LABEL(status_label), PANGO_ELLIPSIZE_END);
	gtk_style_context_add_class(gtk_widget_get_style_context(status_label), "status");
	gtk_box_pack_start(GTK_BOX(st), status_spin, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(st), status_label, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(side), st, FALSE, FALSE, 0);
	mini = mini_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(mini), "mini");
	gtk_box_pack_end(GTK_BOX(side), mini, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(body), side, FALSE, FALSE, 0);

	/* The view, with its title. */
	GtkWidget *main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(main), "main");
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_start(head, 18);
	gtk_widget_set_margin_end(head, 14);
	gtk_widget_set_margin_top(head, 8);
	gtk_widget_set_margin_bottom(head, 2);
	GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	title = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(title), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(title), "title");
	subtitle = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(subtitle), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(subtitle), "subtitle");
	gtk_widget_set_no_show_all(subtitle, TRUE);
	gtk_box_pack_start(GTK_BOX(tb), title, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), subtitle, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(head), tb, TRUE, TRUE, 0);
	GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(nav), "linked");
	gtk_style_context_add_class(gtk_widget_get_style_context(nav), "nav");
	gtk_widget_set_valign(nav, GTK_ALIGN_CENTER);
	GtkWidget *prev = tool_button("‹", "Previous");
	GtkWidget *today = tool_button("Today", "Go to today");
	GtkWidget *next = tool_button("›", "Next");
	g_signal_connect(prev, "clicked", G_CALLBACK(on_prev), NULL);
	g_signal_connect(today, "clicked", G_CALLBACK(on_today), NULL);
	g_signal_connect(next, "clicked", G_CALLBACK(on_next), NULL);
	gtk_box_pack_start(GTK_BOX(nav), prev, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(nav), today, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(nav), next, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(head), nav, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(main), head, FALSE, FALSE, 0);

	stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
	grid = grid_new();
	month = month_new();
	year = year_new();
	results_list = gtk_list_box_new();
	g_signal_connect(results_list, "row-activated", G_CALLBACK(on_result), NULL);
	results = gtk_scrolled_window_new(NULL, NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(results), "results");
	gtk_container_add(GTK_CONTAINER(results), results_list);
	gtk_stack_add_named(GTK_STACK(stack), grid, "grid");
	gtk_stack_add_named(GTK_STACK(stack), month, "month");
	gtk_stack_add_named(GTK_STACK(stack), year, "year");
	gtk_stack_add_named(GTK_STACK(stack), results, "results");
	gtk_box_pack_start(GTK_BOX(main), stack, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(body), main, TRUE, TRUE, 0);

	gtk_widget_show_all(outer);
	gtk_widget_set_visible(side, settings.sidebar);
	update_dark();
	window_reload_calendars();
	last_day = day_floor(now_s());
	if (!view_date)
		view_date = last_day;
	show_view();
	gtk_window_present(GTK_WINDOW(main_window));
	gtk_window_set_focus(GTK_WINDOW(main_window), NULL);
	grid_scroll_to_hour(grid, -2);

	store_load(loaded, NULL);
	store_watch(store_changed);
	minute_next();
	sync_timer = g_timeout_add_seconds(60, sync_tick, NULL);
	window_sync(FALSE);
}

void window_reload_all(void)
{
	window_select(NULL);
	editor_close();
	store_free_all();
	store_init();
	window_reload_calendars();
	store_load(loaded, NULL);
	store_watch(store_changed);
	window_refresh();
}

void window_open_ics(GFile *f)
{
	g_autofree char *path = g_file_get_path(f);
	if (path && main_window)
		import_dialog(GTK_WINDOW(main_window), path);
}
