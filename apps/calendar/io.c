/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Importing and exporting .ics files.
 *
 * An imported file's events are split, one file per event (with any occurrences changed
 * on their own, which share its UID), each with the VTIMEZONEs its times name. An
 * event already in the calendar with the same UID is replaced: importing a newer copy
 * of a file updates it. Exporting writes a calendar's events into one file. */
#include "cal.h"

#include <stdlib.h>
#include <string.h>

static void tzids_of(icalcomponent *c, GHashTable *out)
{
	for (icalproperty *p = icalcomponent_get_first_property(c, ICAL_ANY_PROPERTY); p;
	     p = icalcomponent_get_next_property(c, ICAL_ANY_PROPERTY)) {
		icalparameter *tz = icalproperty_get_first_parameter(p, ICAL_TZID_PARAMETER);
		if (tz && icalparameter_get_tzid(tz))
			g_hash_table_add(out, g_strdup(icalparameter_get_tzid(tz)));
	}
}

static void add_vtimezones(icalcomponent *to, icalcomponent *from, GHashTable *tzids)
{
	for (icalcomponent *z = icalcomponent_get_first_component(from, ICAL_VTIMEZONE_COMPONENT); z;
	     z = icalcomponent_get_next_component(from, ICAL_VTIMEZONE_COMPONENT)) {
		icalproperty *id = icalcomponent_get_first_property(z, ICAL_TZID_PROPERTY);
		if (id && g_hash_table_contains(tzids, icalproperty_get_tzid(id)))
			icalcomponent_add_component(to, icalcomponent_new_clone(z));
	}
}

int import_ics(const char *path, Calendar *into, GError **err)
{
	if (!calendar_writable(into)) {
		g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_PERM, "“%s” can't be changed.", into ? into->name : "");
		return -1;
	}
	g_autofree char *data = NULL;
	gsize len;
	if (!g_file_get_contents(path, &data, &len, err))
		return -1;
	if (!g_utf8_validate(data, (gssize)len, NULL)) {
		/* Old files in Latin-1 (Windows' Outlook): take them as that. */
		char *conv = g_convert(data, (gssize)len, "UTF-8", "WINDOWS-1252", NULL, NULL, NULL);
		if (!conv) {
			g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "The file isn't text Calendar can read.");
			return -1;
		}
		g_free(data);
		data = conv;
	}
	icalcomponent *root = icalparser_parse_string(data);
	if (!root) {
		g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "The file isn't an iCalendar (.ics) file.");
		return -1;
	}
	/* Several VCALENDARs in one file are wrapped in an XROOT. */
	GPtrArray *cals = g_ptr_array_new();
	if (icalcomponent_isa(root) == ICAL_VCALENDAR_COMPONENT) {
		g_ptr_array_add(cals, root);
	} else {
		for (icalcomponent *c = icalcomponent_get_first_component(root, ICAL_VCALENDAR_COMPONENT); c;
		     c = icalcomponent_get_next_component(root, ICAL_VCALENDAR_COMPONENT))
			g_ptr_array_add(cals, c);
		if (!cals->len && icalcomponent_isa(root) == ICAL_VEVENT_COMPONENT) {
			icalcomponent *wrap = icalcomponent_new(ICAL_VCALENDAR_COMPONENT);
			icalcomponent_add_component(wrap, root);
			root = wrap;
			g_ptr_array_add(cals, root);
		}
	}
	/* The UIDs already in the calendar. */
	g_autoptr(GHashTable) have = g_hash_table_new(g_str_hash, g_str_equal);
	for (guint i = 0; i < into->events->len; i++) {
		Event *e = into->events->pdata[i];
		if (e->uid)
			g_hash_table_insert(have, e->uid, e);
	}
	int count = 0;
	for (guint ci = 0; ci < cals->len; ci++) {
		icalcomponent *cal = cals->pdata[ci];
		/* UID -> its VEVENTs */
		g_autoptr(GHashTable) groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_ptr_array_unref);
		g_autoptr(GPtrArray) order = g_ptr_array_new();
		for (icalcomponent *v = icalcomponent_get_first_component(cal, ICAL_VEVENT_COMPONENT); v;
		     v = icalcomponent_get_next_component(cal, ICAL_VEVENT_COMPONENT)) {
			if (!icalcomponent_get_first_property(v, ICAL_DTSTART_PROPERTY))
				continue;
			const char *uid = icalcomponent_get_uid(v);
			g_autofree char *made = NULL;
			if (!uid || !*uid) {
				g_autofree char *u = g_uuid_string_random();
				made = g_ascii_strup(u, -1);
				icalcomponent_set_uid(v, made);
				uid = made;
			}
			GPtrArray *g = g_hash_table_lookup(groups, uid);
			if (!g) {
				g = g_ptr_array_new();
				g_hash_table_insert(groups, g_strdup(uid), g);
				g_ptr_array_add(order, g);
			}
			g_ptr_array_add(g, v);
		}
		for (guint gi = 0; gi < order->len; gi++) {
			GPtrArray *g = order->pdata[gi];
			icalcomponent *one = icalcomponent_new(ICAL_VCALENDAR_COMPONENT);
			icalcomponent_add_property(one, icalproperty_new_version("2.0"));
			icalcomponent_add_property(one, icalproperty_new_prodid("-//G4 Linux//Calendar " CAL_VERSION "//EN"));
			g_autoptr(GHashTable) tzids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
			for (guint k = 0; k < g->len; k++)
				tzids_of(g->pdata[k], tzids);
			add_vtimezones(one, cal, tzids);
			for (guint k = 0; k < g->len; k++)
				icalcomponent_add_component(one, icalcomponent_new_clone(g->pdata[k]));
			const char *uid = icalcomponent_get_uid(g->pdata[0]);
			Event *old = g_hash_table_lookup(have, uid);
			g_autofree char *file = old ? g_strdup(old->file) : vdir_item_name(uid, ".ics");
			g_autofree char *out = g_build_filename(into->dir, file, NULL);
			char *text = icalcomponent_as_ical_string_r(one);
			if (vdir_write(out, text, strlen(text), NULL))
				count++;
			free(text);
			icalcomponent_free(one);
		}
	}
	g_ptr_array_free(cals, TRUE);
	icalcomponent_free(root);
	store_reload_dir(into->dir);
	return count;
}

gboolean export_ics(Calendar *c, const char *path, GError **err)
{
	icalcomponent *out = icalcomponent_new(ICAL_VCALENDAR_COMPONENT);
	icalcomponent_add_property(out, icalproperty_new_version("2.0"));
	icalcomponent_add_property(out, icalproperty_new_prodid("-//G4 Linux//Calendar " CAL_VERSION "//EN"));
	icalproperty *name = icalproperty_new_x(c->name);
	icalproperty_set_x_name(name, "X-WR-CALNAME");
	icalcomponent_add_property(out, name);
	g_autofree char *col = color_hex(c->color);
	icalproperty *colp = icalproperty_new_x(col);
	icalproperty_set_x_name(colp, "X-APPLE-CALENDAR-COLOR");
	icalcomponent_add_property(out, colp);
	g_autoptr(GHashTable) zones = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	for (guint i = 0; i < c->events->len; i++) {
		Event *e = c->events->pdata[i];
		if (c->birthdays) {
			icalcomponent *v = icalcomponent_new(ICAL_VEVENT_COMPONENT);
			g_autofree char *uid = g_strdup_printf("birthday-%s", e->uid);
			icalcomponent_set_uid(v, uid);
			icalcomponent_set_summary(v, e->summary);
			icalcomponent_add_property(v, new_time_prop(ICAL_DTSTART_PROPERTY, e->start, TRUE));
			struct icalrecurrencetype r;
			icalrecurrencetype_clear(&r);
			r.freq = ICAL_YEARLY_RECURRENCE;
			icalcomponent_add_property(v, icalproperty_new_rrule(r));
			icalcomponent_add_component(out, v);
			continue;
		}
		gboolean keep = e->root != NULL;
		icalcomponent *root = event_root(e);
		if (!root)
			continue;
		for (icalcomponent *z = icalcomponent_get_first_component(root, ICAL_VTIMEZONE_COMPONENT); z;
		     z = icalcomponent_get_next_component(root, ICAL_VTIMEZONE_COMPONENT)) {
			icalproperty *id = icalcomponent_get_first_property(z, ICAL_TZID_PROPERTY);
			const char *tzid = id ? icalproperty_get_tzid(id) : NULL;
			if (tzid && !g_hash_table_contains(zones, tzid)) {
				g_hash_table_add(zones, g_strdup(tzid));
				icalcomponent_add_component(out, icalcomponent_new_clone(z));
			}
		}
		for (icalcomponent *v = icalcomponent_get_first_component(root, ICAL_VEVENT_COMPONENT); v;
		     v = icalcomponent_get_next_component(root, ICAL_VEVENT_COMPONENT))
			icalcomponent_add_component(out, icalcomponent_new_clone(v));
		if (!keep && !e->recurs) {
			icalcomponent_free(e->root);
			e->root = NULL;
		}
	}
	char *text = icalcomponent_as_ical_string_r(out);
	gboolean ok = g_file_set_contents(path, text, -1, err);
	free(text);
	icalcomponent_free(out);
	return ok;
}

/* ---- Dialogs ---- */

static void tell(GtkWindow *parent, GtkMessageType type, const char *what, const char *why)
{
	GtkWidget *m = gtk_message_dialog_new(parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, type,
					      GTK_BUTTONS_OK, "%s", what);
	if (why)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", why);
	gtk_dialog_run(GTK_DIALOG(m));
	gtk_widget_destroy(m);
}

void import_dialog(GtkWindow *parent, const char *given)
{
	g_autofree char *path = g_strdup(given);
	if (!path) {
		GtkFileChooserNative *fc = gtk_file_chooser_native_new("Import", parent, GTK_FILE_CHOOSER_ACTION_OPEN,
								       "Import", "Cancel");
		GtkFileFilter *f = gtk_file_filter_new();
		gtk_file_filter_set_name(f, "Calendar files (.ics)");
		gtk_file_filter_add_pattern(f, "*.ics");
		gtk_file_filter_add_pattern(f, "*.ICS");
		gtk_file_filter_add_mime_type(f, "text/calendar");
		gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), f);
		if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT)
			path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
		g_object_unref(fc);
		if (!path)
			return;
	}
	/* Which calendar. */
	g_autofree char *base = g_path_get_basename(path);
	GtkWidget *d = gtk_dialog_new_with_buttons("Import", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
						   "Cancel", GTK_RESPONSE_CANCEL, "Import", GTK_RESPONSE_OK, NULL);
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 16);
	gtk_box_set_spacing(GTK_BOX(area), 10);
	g_autofree char *q = g_strdup_printf("Add the events in “%s” to:", base);
	GtkWidget *l = gtk_label_new(q);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_line_wrap(GTK_LABEL(l), TRUE);
	gtk_box_pack_start(GTK_BOX(area), l, FALSE, FALSE, 0);
	GtkWidget *combo = gtk_combo_box_text_new();
	Calendar *def = store_default_calendar();
	int active = 0, n = 0;
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (!calendar_writable(c))
			continue;
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), c->id, c->name);
		if (c == def)
			active = n;
		n++;
	}
	gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), "", "New Calendar");
	gtk_combo_box_set_active(GTK_COMBO_BOX(combo), n ? active : 0);
	gtk_box_pack_start(GTK_BOX(area), combo, FALSE, FALSE, 0);
	gtk_widget_show_all(area);
	int r = gtk_dialog_run(GTK_DIALOG(d));
	g_autofree char *id = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo)));
	gtk_widget_destroy(d);
	if (r != GTK_RESPONSE_OK || !id)
		return;
	Calendar *into = *id ? store_find_id(id) : NULL;
	if (!into) {
		g_autofree char *root = vdir_root(DAV_CALDAV);
		g_autofree char *name = g_strdup(base);
		char *dot = strrchr(name, '.');
		if (dot)
			*dot = 0;
		g_autofree char *col = color_hex(palette[g_random_int_range(0, 7)]);
		g_autofree char *dir = vdir_create(root, NULL, name, col, NULL);
		store_rescan();
		into = store_find_dir(dir);
		window_reload_calendars();
	}
	if (!into)
		return;
	GdkWindow *gw = gtk_widget_get_window(GTK_WIDGET(parent));
	GdkCursor *busy = gw ? gdk_cursor_new_from_name(gdk_window_get_display(gw), "wait") : NULL;
	if (gw)
		gdk_window_set_cursor(gw, busy);
	while (gtk_events_pending())
		gtk_main_iteration();
	GError *err = NULL;
	int count = import_ics(path, into, &err);
	if (gw)
		gdk_window_set_cursor(gw, NULL);
	if (busy)
		g_object_unref(busy);
	if (count < 0) {
		tell(parent, GTK_MESSAGE_WARNING, "The file couldn't be imported.", err->message);
		g_error_free(err);
		return;
	}
	window_refresh();
	window_sync(FALSE);
	g_autofree char *msg = g_strdup_printf("%d event%s added to “%s”.", count, count == 1 ? "" : "s", into->name);
	window_status(msg, FALSE);
}

void export_dialog(GtkWindow *parent, Calendar *c)
{
	if (!c)
		return;
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Export", parent, GTK_FILE_CHOOSER_ACTION_SAVE,
							       "Export", "Cancel");
	gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(fc), TRUE);
	g_autofree char *name = g_strconcat(c->name, ".ics", NULL);
	gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(fc), name);
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT) {
		g_autofree char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
		GError *err = NULL;
		if (!export_ics(c, path, &err)) {
			tell(parent, GTK_MESSAGE_WARNING, "The calendar couldn't be exported.", err->message);
			g_error_free(err);
		}
	}
	g_object_unref(fc);
}
