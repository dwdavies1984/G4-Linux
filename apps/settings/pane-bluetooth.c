/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Bluetooth: on and off, this Mac's name as other devices see it, and its devices: those
 * paired, each with Connect or Disconnect, its battery where it says, and × to remove it;
 * and while the pane is open, the devices nearby, each with Pair. As the Mac's pane, this
 * Mac can be found by other devices while it's open, and looks for theirs.
 *
 * All through BlueZ (bluetoothd) over D-Bus, with GLib's own D-Bus: its object manager
 * (adapters, devices, batteries) and its properties. Pairing's questions come to this
 * pane's own agent (btagent.h, as sheets on the window) while it's open; the menu bar's
 * agent answers those from devices at other times. A paired device is trusted, so it
 * reconnects by itself.
 *
 * Bluetooth turned off stays off when the Mac starts again (G4 Linux's BlueZ remembers
 * it). Show Bluetooth in the menu bar is ~/.config/g4linux/menubar's bluetooth=. */
#define _GNU_SOURCE
#include "settings.h"
#include "btagent.h"

#include <math.h>
#include <string.h>

#define ADAPTER "org.bluez.Adapter1"
#define DEVICE "org.bluez.Device1"
#define BATTERY "org.bluez.Battery1"
#define AGENT_PATH "/org/g4linux/bluetooth/settings"

static GDBusObjectManager *om;
static BtAgent *agent;
static GtkWidget *rune_area, *state_label, *name_label, *power_button, *dev_group, *dev_list, *dev_note, *menubar_check;
static gboolean shown, filling, we_discover, we_made_discoverable;
static guint refill_timer;
static GHashTable *busy;            /* device path -> what's happening ("Pairing…", "Connecting…") */
static gboolean powered;            /* the adapter's, as last seen */

/* ---- The rune, drawn (not an icon: the same in every theme, Light and Dark) ---- */

static void rune_path(cairo_t *cr, double cx, double cy, double h)
{
	double w = h * .27;
	cairo_move_to(cr, cx - w, cy - h / 4);
	cairo_line_to(cr, cx + w, cy + h / 4);
	cairo_line_to(cr, cx, cy + h / 2);
	cairo_line_to(cr, cx, cy - h / 2);
	cairo_line_to(cr, cx + w, cy - h / 4);
	cairo_line_to(cr, cx - w, cy + h / 4);
}

static gboolean on_rune_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double s = MIN(gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	double c = s / 2;
	cairo_arc(cr, c, c, c - 1, 0, 2 * G_PI);
	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, s);
	if (powered) {
		cairo_pattern_add_color_stop_rgb(g, 0, .25, .62, 1);
		cairo_pattern_add_color_stop_rgb(g, 1, .05, .42, .93);
	} else {
		cairo_pattern_add_color_stop_rgb(g, 0, .74, .75, .78);
		cairo_pattern_add_color_stop_rgb(g, 1, .58, .59, .62);
	}
	cairo_set_source(cr, g);
	cairo_fill(cr);
	cairo_pattern_destroy(g);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_set_line_width(cr, s * .06);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	rune_path(cr, c, c, s * .52);
	cairo_stroke(cr);
	return FALSE;
}

/* ---- BlueZ's objects ---- */

static GDBusProxy *iface_of(GDBusObject *o, const char *iface)
{
	return o ? G_DBUS_PROXY(g_dbus_object_get_interface(o, iface)) : NULL;
}

static gboolean prop_bool(GDBusProxy *p, const char *name)
{
	g_autoptr(GVariant) v = p ? g_dbus_proxy_get_cached_property(p, name) : NULL;
	return v && g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(v);
}

static char *prop_str(GDBusProxy *p, const char *name)
{
	g_autoptr(GVariant) v = p ? g_dbus_proxy_get_cached_property(p, name) : NULL;
	/* (strings and object paths alike: a device's Adapter is one) */
	return v && (g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) || g_variant_is_of_type(v, G_VARIANT_TYPE_OBJECT_PATH))
		       ? g_variant_dup_string(v, NULL)
		       : NULL;
}

/* The first adapter (BlueZ's hci0: the Mac's own, or the one plugged in). */
static GDBusProxy *the_adapter(void)
{
	if (!om)
		return NULL;
	GList *objs = g_dbus_object_manager_get_objects(om);
	GDBusProxy *found = NULL;
	for (GList *l = objs; l; l = l->next) {
		GDBusProxy *p = iface_of(l->data, ADAPTER);
		if (p && (!found || strcmp(g_dbus_proxy_get_object_path(p), g_dbus_proxy_get_object_path(found)) < 0)) {
			g_clear_object(&found);
			found = p;
		} else if (p) {
			g_object_unref(p);
		}
	}
	g_list_free_full(objs, g_object_unref);
	return found;
}

static void set_prop(GDBusProxy *p, const char *name, GVariant *value, GAsyncReadyCallback done, gpointer data)
{
	g_dbus_connection_call(g_dbus_proxy_get_connection(p), BT_SERVICE, g_dbus_proxy_get_object_path(p),
			       "org.freedesktop.DBus.Properties", "Set",
			       g_variant_new("(ssv)", g_dbus_proxy_get_interface_name(p), name, value), NULL,
			       G_DBUS_CALL_FLAGS_NONE, -1, NULL, done, data);
}

/* BlueZ's errors, in words. NULL: say nothing (the person cancelled). */
static const char *error_words(GError *e)
{
	g_autofree char *remote = g_dbus_error_get_remote_error(e);
	const char *r = remote ? remote : "";
	if (strstr(r, "AuthenticationCanceled") || strstr(r, "Rejected") || g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		return NULL;
	if (strstr(r, "AuthenticationFailed"))
		return "The codes didn't match, or the device turned the pairing down.";
	if (strstr(r, "AuthenticationTimeout") || strstr(r, "ConnectionAttemptFailed") || strstr(r, "PageTimeout") ||
	    g_error_matches(e, G_IO_ERROR, G_IO_ERROR_TIMED_OUT))
		return "Make sure the device is turned on, in reach, and ready to pair or connect.";
	if (strstr(r, "AlreadyExists"))
		return "The device is paired already.";
	if (strstr(r, "NotReady") || strstr(r, "Blocked"))
		return "Bluetooth is off.";
	if (strstr(r, "NotAvailable") || strstr(r, "NotSupported"))
		return "The device offers nothing this Mac can use: no sound, keys or pointer.";
	if (strstr(r, "InProgress"))
		return "The device is busy with another connection. Try again in a moment.";
	return "Make sure the device is turned on and in reach.";
}

/* ---- The window's state ---- */

static void refill(void);
static gboolean refill_now(gpointer u)
{
	(void)u;
	refill_timer = 0;
	refill();
	return G_SOURCE_REMOVE;
}
/* (Each change of BlueZ's, batched: a search turns up many at once.) */
static void refill_soon(void)
{
	if (shown && !refill_timer)
		refill_timer = g_timeout_add(250, refill_now, NULL);
}

typedef struct {
	char *path, *name, *icon, *address;
	gboolean paired, connected, trusted;
	int battery;                    /* -1: it doesn't say */
	gint16 rssi;
	gboolean in_reach;
} Dev;

static void dev_free(gpointer p)
{
	Dev *d = p;
	g_free(d->path);
	g_free(d->name);
	g_free(d->icon);
	g_free(d->address);
	g_free(d);
}

/* Connected first, then paired, then nearby by signal; each by name. */
static int dev_order(gconstpointer a, gconstpointer b)
{
	const Dev *x = *(Dev *const *)a, *y = *(Dev *const *)b;
	int rx = x->connected ? 0 : x->paired ? 1 : 2, ry = y->connected ? 0 : y->paired ? 1 : 2;
	if (rx != ry)
		return rx - ry;
	return g_utf8_collate(x->name, y->name);
}

static GPtrArray *devices(const char *adapter_path)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(dev_free);
	GList *objs = om ? g_dbus_object_manager_get_objects(om) : NULL;
	for (GList *l = objs; l; l = l->next) {
		g_autoptr(GDBusProxy) p = iface_of(l->data, DEVICE);
		if (!p)
			continue;
		g_autofree char *owner = prop_str(p, "Adapter");
		if (adapter_path && g_strcmp0(owner, adapter_path))
			continue;
		Dev *d = g_new0(Dev, 1);
		d->path = g_strdup(g_dbus_proxy_get_object_path(p));
		d->paired = prop_bool(p, "Paired") || prop_bool(p, "Bonded");
		d->connected = prop_bool(p, "Connected");
		d->trusted = prop_bool(p, "Trusted");
		d->address = prop_str(p, "Address");
		/* Nearby devices only with a name of their own: as the Mac, not a list of addresses. */
		g_autofree char *own = prop_str(p, "Name");
		d->name = prop_str(p, "Alias");
		g_autoptr(GVariant) rssi = g_dbus_proxy_get_cached_property(p, "RSSI");
		d->in_reach = rssi != NULL;
		d->rssi = rssi ? g_variant_get_int16(rssi) : -127;
		if (!d->paired && (!own || !d->in_reach)) {
			dev_free(d);
			continue;
		}
		d->icon = prop_str(p, "Icon");
		d->battery = -1;
		g_autoptr(GDBusProxy) bat = iface_of(l->data, BATTERY);
		g_autoptr(GVariant) pc = bat ? g_dbus_proxy_get_cached_property(bat, "Percentage") : NULL;
		if (pc && g_variant_is_of_type(pc, G_VARIANT_TYPE_BYTE))
			d->battery = g_variant_get_byte(pc);
		if (!d->name)
			d->name = g_strdup(d->address ? d->address : "Device");
		g_ptr_array_add(out, d);
	}
	g_list_free_full(objs, g_object_unref);
	g_ptr_array_sort(out, dev_order);
	return out;
}

/* ---- What the buttons do ---- */

static GDBusProxy *device_proxy(const char *path)
{
	GDBusObject *o = om ? g_dbus_object_manager_get_object(om, path) : NULL;
	GDBusProxy *p = iface_of(o, DEVICE);
	g_clear_object(&o);
	return p;
}

static void call_done_message(GError *e, const char *what, const char *name)
{
	const char *words = error_words(e);
	if (!words || !settings_window)
		return;
	g_autofree char *t = g_strdup_printf(what, name);
	message(t, words);
}

static void on_connected(GObject *o, GAsyncResult *res, gpointer u)
{
	g_autofree char *path = u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(o), res, &e);
	if (busy)
		g_hash_table_remove(busy, path);
	if (!r) {
		g_autofree char *name = bt_device_name(G_DBUS_CONNECTION(o), path);
		call_done_message(e, "“%s” couldn't be connected.", name);
	}
	refill_soon();
}

static void device_call(const char *path, const char *method, const char *doing, int timeout_ms, GAsyncReadyCallback done)
{
	g_autoptr(GDBusProxy) p = device_proxy(path);
	if (!p)
		return;
	if (doing)
		g_hash_table_replace(busy, g_strdup(path), g_strdup(doing));
	g_dbus_connection_call(g_dbus_proxy_get_connection(p), BT_SERVICE, path, DEVICE, method, NULL, NULL,
			       G_DBUS_CALL_FLAGS_NONE, timeout_ms, NULL, done, g_strdup(path));
	refill_soon();
}

static void on_paired(GObject *o, GAsyncResult *res, gpointer u)
{
	g_autofree char *path = u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(o), res, &e);
	if (!r) {
		if (busy)
			g_hash_table_remove(busy, path);
		g_autofree char *name = bt_device_name(G_DBUS_CONNECTION(o), path);
		call_done_message(e, "“%s” couldn't be paired.", name);
		refill_soon();
		return;
	}
	/* Paired: trusted (it may reconnect by itself, before anyone logs in), then connected. */
	bt_set_trusted(G_DBUS_CONNECTION(o), path);
	if (busy)
		device_call(path, "Connect", "Connecting…", 45000, on_connected);
}

static void on_connect(GtkButton *b, gpointer u)
{
	(void)u;
	const char *path = g_object_get_data(G_OBJECT(b), "path");
	gboolean paired = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "paired"));
	gboolean connected = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "connected"));
	if (connected)
		device_call(path, "Disconnect", "Disconnecting…", 20000, on_connected);
	else if (paired)
		device_call(path, "Connect", "Connecting…", 45000, on_connected);
	else
		device_call(path, "Pair", "Pairing…", 90000, on_paired);   /* (the person may take a while over a code) */
}

static void on_removed(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(o), res, &e);
	if (!r && settings_window)
		message("The device couldn't be removed.", e->message);
	refill_soon();
}

static void on_remove(GtkButton *b, gpointer u)
{
	(void)u;
	const char *path = g_object_get_data(G_OBJECT(b), "path");
	g_autoptr(GDBusProxy) adapter = the_adapter();
	if (!adapter)
		return;
	g_autofree char *name = bt_device_name(g_dbus_proxy_get_connection(adapter), path);
	g_autofree char *t = g_strdup_printf("Are you sure you want to remove “%s”?", name);
	if (!confirm(t, "You'll need to pair it again to use it with this Mac.", "Remove"))
		return;
	g_dbus_connection_call(g_dbus_proxy_get_connection(adapter), BT_SERVICE, g_dbus_proxy_get_object_path(adapter),
			       ADAPTER, "RemoveDevice", g_variant_new("(o)", path), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL,
			       on_removed, NULL);
}

static void on_power_set(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(o), res, &e);
	gtk_widget_set_sensitive(power_button, TRUE);
	if (!r && settings_window)
		message("Bluetooth couldn't be turned on or off.", e->message);
	refill_soon();
}

static void on_power(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	g_autoptr(GDBusProxy) adapter = the_adapter();
	if (!adapter)
		return;
	gtk_widget_set_sensitive(power_button, FALSE);
	set_prop(adapter, "Powered", g_variant_new_boolean(!prop_bool(adapter, "Powered")), on_power_set, NULL);
}

static void on_menubar(GObject *o, GParamSpec *ps, gpointer u)
{
	(void)ps; (void)u;
	if (filling)
		return;
	g_autofree char *f = config_path("menubar");
	g_autoptr(KvFile) kv = kv_load(f, "# The menu bar's items, from System Settings.\n");
	kv_set_bool(kv, "bluetooth", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(o)));
	kv_save(kv);
	shell_open("menubar");
}

/* ---- Looking for devices, and being found, while the pane is open ---- */

static void search(gboolean on)
{
	g_autoptr(GDBusProxy) adapter = the_adapter();
	if (!adapter)
		return;
	GDBusConnection *bus = g_dbus_proxy_get_connection(adapter);
	const char *path = g_dbus_proxy_get_object_path(adapter);
	gboolean p = prop_bool(adapter, "Powered");
	if (on && p) {
		if (!we_discover) {
			/* (Ours alone: BlueZ stops it if System Settings closes without saying.) */
			g_dbus_connection_call(bus, BT_SERVICE, path, ADAPTER, "StartDiscovery", NULL, NULL, G_DBUS_CALL_FLAGS_NONE,
					       -1, NULL, NULL, NULL);
			we_discover = TRUE;
		}
		if (!we_made_discoverable && !prop_bool(adapter, "Discoverable")) {
			set_prop(adapter, "Discoverable", g_variant_new_boolean(TRUE), NULL, NULL);
			we_made_discoverable = TRUE;
		}
	} else {
		if (we_discover)
			g_dbus_connection_call(bus, BT_SERVICE, path, ADAPTER, "StopDiscovery", NULL, NULL, G_DBUS_CALL_FLAGS_NONE,
					       -1, NULL, NULL, NULL);
		we_discover = FALSE;
		if (we_made_discoverable && p)
			set_prop(adapter, "Discoverable", g_variant_new_boolean(FALSE), NULL, NULL);
		we_made_discoverable = FALSE;
	}
}

/* ---- The list ---- */

static GtkWidget *device_row(Dev *d)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	const char *icon = d->icon && gtk_icon_theme_has_icon(gtk_icon_theme_get_default(), d->icon) ? d->icon : "bluetooth";
	GtkWidget *img = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_DND);
	gtk_image_set_pixel_size(GTK_IMAGE(img), 32);
	gtk_box_pack_start(GTK_BOX(row), img, FALSE, FALSE, 0);

	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
	gtk_widget_set_valign(col, GTK_ALIGN_CENTER);
	GtkWidget *name = gtk_label_new(d->name);
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
	gtk_box_pack_start(GTK_BOX(col), name, FALSE, FALSE, 0);
	const char *doing = g_hash_table_lookup(busy, d->path);
	g_autofree char *state = NULL;
	if (doing)
		state = g_strdup(doing);
	else if (d->connected && d->battery >= 0)
		state = g_strdup_printf("Connected · Battery %d%%", d->battery);
	else
		state = g_strdup(d->connected ? "Connected" : d->paired ? "Not Connected" : "");
	if (*state)
		gtk_box_pack_start(GTK_BOX(col), note_new(state), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);

	GtkWidget *act = gtk_button_new_with_label(d->connected ? "Disconnect" : d->paired ? "Connect" : "Pair");
	gtk_widget_set_valign(act, GTK_ALIGN_CENTER);
	g_object_set_data_full(G_OBJECT(act), "path", g_strdup(d->path), g_free);
	g_object_set_data(G_OBJECT(act), "paired", GINT_TO_POINTER(d->paired));
	g_object_set_data(G_OBJECT(act), "connected", GINT_TO_POINTER(d->connected));
	g_signal_connect(act, "clicked", G_CALLBACK(on_connect), NULL);
	gtk_widget_set_sensitive(act, powered && !doing);
	gtk_box_pack_start(GTK_BOX(row), act, FALSE, FALSE, 0);
	if (d->paired) {
		GtkWidget *rm = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
		gtk_button_set_relief(GTK_BUTTON(rm), GTK_RELIEF_NONE);
		gtk_widget_set_valign(rm, GTK_ALIGN_CENTER);
		gtk_widget_set_tooltip_text(rm, "Remove this device");
		g_object_set_data_full(G_OBJECT(rm), "path", g_strdup(d->path), g_free);
		g_signal_connect(rm, "clicked", G_CALLBACK(on_remove), NULL);
		gtk_widget_set_sensitive(rm, !doing);
		gtk_box_pack_start(GTK_BOX(row), rm, FALSE, FALSE, 0);
	} else {
		/* (as wide as × is, so the buttons line up) */
		GtkWidget *gap = gtk_label_new("");
		gtk_widget_set_size_request(gap, 30, -1);
		gtk_box_pack_start(GTK_BOX(row), gap, FALSE, FALSE, 0);
	}
	return row;
}

static gboolean have_hci(void)
{
	g_autofree char *dir = sys_path("/sys/class/bluetooth");
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));)
		if (g_str_has_prefix(n, "hci") && !strchr(n, ':'))
			return TRUE;
	return FALSE;
}

static void refill(void)
{
	if (!state_label)
		return;
	filling = TRUE;
	g_autofree char *mf = config_path("menubar");
	g_autoptr(KvFile) mb = kv_load(mf, NULL);
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(menubar_check), kv_get_bool(mb, "bluetooth", TRUE));
	filling = FALSE;

	GList *kids = gtk_container_get_children(GTK_CONTAINER(dev_list));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_object_set_data(G_OBJECT(dev_list), "g4s-rows", NULL);

	g_autoptr(GDBusProxy) adapter = the_adapter();
	gboolean running = om && g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(om));
	powered = adapter && prop_bool(adapter, "Powered");
	gtk_widget_queue_draw(rune_area);
	if (!adapter) {
		gtk_label_set_text(GTK_LABEL(state_label), "Bluetooth: Not Available");
		gtk_label_set_text(GTK_LABEL(name_label),
				   running || !have_hci() ? "This Mac has no Bluetooth that Linux can use. A USB Bluetooth "
							    "adapter works as soon as it's plugged in."
							  : "Bluetooth isn't running on this Mac.");
		gtk_widget_hide(power_button);
		gtk_widget_set_sensitive(dev_group, FALSE);
		gtk_label_set_text(GTK_LABEL(dev_note), "");
		settings_fit();
		return;
	}
	gtk_widget_show(power_button);
	gtk_widget_set_sensitive(dev_group, TRUE);
	gtk_label_set_text(GTK_LABEL(state_label), powered ? "Bluetooth: On" : "Bluetooth: Off");
	gtk_button_set_label(GTK_BUTTON(power_button), powered ? "Turn Bluetooth Off" : "Turn Bluetooth On");
	g_autofree char *alias = prop_str(adapter, "Alias");
	g_autofree char *found = powered && prop_bool(adapter, "Discoverable")
					 ? g_strdup_printf("Now discoverable as “%s”.", alias ? alias : "this Mac")
					 : g_strdup(powered ? "" : "Turn Bluetooth on to use your Bluetooth devices.");
	gtk_label_set_text(GTK_LABEL(name_label), found);

	g_autoptr(GPtrArray) devs = devices(g_dbus_proxy_get_object_path(adapter));
	int nearby = 0;
	for (guint i = 0; i < devs->len; i++) {
		Dev *d = devs->pdata[i];
		if (!d->paired && !powered)
			continue;
		nearby += !d->paired;
		GtkWidget *r = device_row(d);
		gtk_widget_set_margin_top(r, 3);
		gtk_widget_set_margin_bottom(r, 3);
		group_add(dev_list, r);
	}
	if (!devs->len) {
		GtkWidget *none = gtk_label_new(powered ? "No devices yet." : "No devices.");
		gtk_label_set_xalign(GTK_LABEL(none), 0);
		gtk_style_context_add_class(gtk_widget_get_style_context(none), "dim-label");
		group_add(dev_list, none);
	}
	gtk_widget_show_all(dev_list);
	gboolean searching = powered && prop_bool(adapter, "Discovering");
	gtk_label_set_text(GTK_LABEL(dev_note),
			   !powered ? "" : searching ? "Looking for devices nearby. Turn a device on and make it ready to pair "
						       "(its instructions say how), then click Pair."
						     : nearby ? "" : "Devices nearby show here while this pane is open.");
	/* (Bluetooth turned on while the pane is open: look, and be found.) */
	if (shown)
		search(TRUE);
	settings_fit();
}

/* ---- BlueZ's signals ---- */

static void on_props_changed(GDBusObjectManagerClient *m, GDBusObjectProxy *o, GDBusProxy *p, GVariant *changed,
			     GStrv invalidated, gpointer u)
{
	(void)m; (void)o; (void)invalidated; (void)u;
	/* (A search reports each device's signal over and over: that alone changes nothing shown.) */
	GVariantIter it;
	const char *key;
	gboolean matters = FALSE;
	g_variant_iter_init(&it, changed);
	while (g_variant_iter_next(&it, "{&sv}", &key, NULL))
		if (strcmp(key, "RSSI") && strcmp(key, "TxPower") && strcmp(key, "ManufacturerData") && strcmp(key, "ServiceData"))
			matters = TRUE;
	/* Being found ran out (DiscoverableTimeout) while the pane is open: again. */
	gboolean disc;
	if (!strcmp(g_dbus_proxy_get_interface_name(p), ADAPTER) && g_variant_lookup(changed, "Discoverable", "b", &disc) &&
	    !disc && shown && we_made_discoverable)
		we_made_discoverable = FALSE;
	if (matters)
		refill_soon();
}

static void on_objects_changed(void) { refill_soon(); }

/* ---- The pane ---- */

static GtkWindow *agent_parent(void) { return settings_window ? GTK_WINDOW(settings_window) : NULL; }

void bluetooth_shown(void)
{
	shown = TRUE;
	if (!busy)
		busy = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	if (!agent)
		agent = bt_agent_new(AGENT_PATH, FALSE, agent_parent);
	refill();
	search(TRUE);
}

void bluetooth_hidden(void)
{
	shown = FALSE;
	search(FALSE);
	bt_agent_free(agent);
	agent = NULL;
	if (refill_timer)
		g_source_remove(refill_timer);
	refill_timer = 0;
}

GtkWidget *bluetooth_build(void)
{
	GtkWidget *page = page_new();
	GtkWidget *g = group_new(page, NULL);
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	rune_area = gtk_drawing_area_new();
	gtk_widget_set_size_request(rune_area, 64, 64);
	gtk_widget_set_valign(rune_area, GTK_ALIGN_CENTER);
	g_signal_connect(rune_area, "draw", G_CALLBACK(on_rune_draw), NULL);
	gtk_box_pack_start(GTK_BOX(top), rune_area, FALSE, FALSE, 0);
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	gtk_widget_set_valign(col, GTK_ALIGN_CENTER);
	state_label = gtk_label_new("Bluetooth");
	gtk_label_set_xalign(GTK_LABEL(state_label), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(state_label), "g4s-big");
	name_label = note_new("");
	gtk_box_pack_start(GTK_BOX(col), state_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), name_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(top), col, TRUE, TRUE, 0);
	power_button = gtk_button_new_with_label("Turn Bluetooth Off");
	gtk_widget_set_valign(power_button, GTK_ALIGN_CENTER);
	g_signal_connect(power_button, "clicked", G_CALLBACK(on_power), NULL);
	gtk_widget_set_no_show_all(power_button, TRUE);
	gtk_box_pack_start(GTK_BOX(top), power_button, FALSE, FALSE, 0);
	group_add(g, top);

	dev_list = group_new(page, "Devices");
	dev_group = dev_list;
	dev_note = row_note(page, "");
	gtk_widget_set_margin_start(dev_note, 16);   /* (under the list, not the controls' column) */

	g = group_new(page, NULL);
	menubar_check = switch_new(TRUE, G_CALLBACK(on_menubar), NULL);
	group_row(g, "Show Bluetooth in menu bar", menubar_check);

	/* BlueZ: adapters, devices and batteries, as they come and go. */
	g_autoptr(GError) e = NULL;
	om = g_dbus_object_manager_client_new_for_bus_sync(G_BUS_TYPE_SYSTEM, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START,
							   BT_SERVICE, "/", NULL, NULL, NULL, NULL, &e);
	if (om) {
		g_signal_connect(om, "object-added", G_CALLBACK(on_objects_changed), NULL);
		g_signal_connect(om, "object-removed", G_CALLBACK(on_objects_changed), NULL);
		g_signal_connect(om, "interface-added", G_CALLBACK(on_objects_changed), NULL);
		g_signal_connect(om, "interface-removed", G_CALLBACK(on_objects_changed), NULL);
		g_signal_connect(om, "notify::name-owner", G_CALLBACK(on_objects_changed), NULL);
		g_signal_connect(om, "interface-proxy-properties-changed", G_CALLBACK(on_props_changed), NULL);
	}
	bluetooth_shown();
	return page;
}
