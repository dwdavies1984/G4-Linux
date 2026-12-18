/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * bluetooth.h: Bluetooth in the menu bar (g4-shell), as on the Mac: the rune, dim while
 * Bluetooth is off and with three dots beside it while a device is connected; its menu
 * says whether Bluetooth is on and turns it on or off, lists the devices this Mac has
 * paired (each with Connect or Disconnect, and its battery where it says; a phone that
 * shares its connection, Connect to Network: BlueZ's network profile makes bnep0, and
 * dhcpcd takes it as any other interface), and opens System Settings' Bluetooth pane. Shown only while the Mac has a Bluetooth adapter
 * (BlueZ's), and while ~/.config/g4linux/menubar's bluetooth= isn't no.
 *
 * Also BlueZ's default pairing agent (btagent.h): a device that asks to pair, or a
 * keyboard showing its code, gets the Mac's alert in the middle of the screen; System
 * Settings answers the pairing it starts itself, as sheets.
 *
 * And the volume: ~/.asoundrc names the sound output (System Settings, and g4-settingsd
 * as Bluetooth headphones connect and go), so the volume keys and the menu bar's slider
 * take the mixer afresh whenever it changes: a Bluetooth device's own volume while it
 * plays.
 *
 * Everything through GLib's D-Bus: BlueZ's object manager, its properties and methods.
 * Included by g4-shell.c (after the menus' and sound's helpers); bluetooth_bar_item()
 * adds the item and starts the rest.
 */
#include "btagent.h"

#define BT_ADAPTER "org.bluez.Adapter1"
#define BT_DEVICE "org.bluez.Device1"

static GDBusObjectManager *bt_om;
static GtkWidget *bt_item, *bt_area;
static BtAgent *bt_agent;
static gboolean bt_have, bt_on, bt_linked;   /* an adapter; powered; a device connected */
static GFileMonitor *asoundrc_watch;

static GDBusProxy *bt_iface(GDBusObject *o, const char *iface)
{
	return o ? G_DBUS_PROXY(g_dbus_object_get_interface(o, iface)) : NULL;
}

static gboolean bt_bool(GDBusProxy *p, const char *name)
{
	g_autoptr(GVariant) v = p ? g_dbus_proxy_get_cached_property(p, name) : NULL;
	return v && g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(v);
}

/* The first adapter (hci0), if there is one. */
static GDBusProxy *bt_adapter(void)
{
	GList *objs = bt_om ? g_dbus_object_manager_get_objects(bt_om) : NULL;
	GDBusProxy *found = NULL;
	for (GList *l = objs; l; l = l->next) {
		GDBusProxy *p = bt_iface(l->data, BT_ADAPTER);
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

static void bt_show(void)
{
	if (!bt_item)
		return;
	g_autoptr(GDBusProxy) a = bt_adapter();
	bt_have = a != NULL;
	bt_on = bt_bool(a, "Powered");
	bt_linked = FALSE;
	GList *objs = bt_om ? g_dbus_object_manager_get_objects(bt_om) : NULL;
	for (GList *l = objs; l && bt_on; l = l->next) {
		g_autoptr(GDBusProxy) d = bt_iface(l->data, BT_DEVICE);
		bt_linked = bt_linked || bt_bool(d, "Connected");
	}
	g_list_free_full(objs, g_object_unref);
	gtk_widget_set_visible(bt_item, bt_have && bar_bluetooth);
	gtk_widget_queue_draw(bt_area);
}

static gboolean draw_bluetooth(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	/* The rune, 15 high on the menu bar's middle; three dots at its right while connected. */
	double cx = 6.5, cy = floor(gtk_widget_get_allocated_height(w) / 2.) + .5, h = 15, s = h * .27;
	ink(w, cr, bt_on ? 1 : .35);
	cairo_set_line_width(cr, 1.5);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_move_to(cr, cx - s, cy - h / 4);
	cairo_line_to(cr, cx + s, cy + h / 4);
	cairo_line_to(cr, cx, cy + h / 2);
	cairo_line_to(cr, cx, cy - h / 2);
	cairo_line_to(cr, cx + s, cy - h / 4);
	cairo_line_to(cr, cx - s, cy + h / 4);
	cairo_stroke(cr);
	if (bt_on && bt_linked)
		for (int i = -1; i <= 1; i++) {
			cairo_arc(cr, 14, cy + i * 4.5, 1.15, 0, 2 * G_PI);
			cairo_fill(cr);
		}
	return TRUE;
}

/* ---- The menu ---- */

static void bt_call(const char *path, const char *iface, const char *method, GVariant *args)
{
	if (!bt_om)
		return;
	GDBusConnection *bus = g_dbus_object_manager_client_get_connection(G_DBUS_OBJECT_MANAGER_CLIENT(bt_om));
	g_dbus_connection_call(bus, BT_SERVICE, path, iface, method, args, NULL, G_DBUS_CALL_FLAGS_NONE, 45000, NULL, NULL,
			       NULL);
}

static void on_bt_power(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	g_autoptr(GDBusProxy) a = bt_adapter();
	if (a)
		bt_call(g_dbus_proxy_get_object_path(a), "org.freedesktop.DBus.Properties", "Set",
			g_variant_new("(ssv)", BT_ADAPTER, "Powered", g_variant_new_boolean(!bt_bool(a, "Powered"))));
}

static void on_bt_device(GtkMenuItem *m, gpointer method)
{
	const char *path = g_object_get_data(G_OBJECT(m), "path");
	if (path)
		bt_call(path, BT_DEVICE, method, NULL);
}

/* A phone's Internet, over Bluetooth (PAN: BlueZ's network profile, the kernel's BNEP). */
static void on_bt_network(GtkMenuItem *m, gpointer on)
{
	const char *path = g_object_get_data(G_OBJECT(m), "path");
	if (path)
		bt_call(path, "org.bluez.Network1", on ? "Connect" : "Disconnect", on ? g_variant_new("(s)", "nap") : NULL);
}

typedef struct {
	char *path, *name;
	gboolean connected;
	int battery;
	int network;                    /* -1: shares no connection; 0, 1: its network not used, used */
} BtMenuDev;

static int bt_by_name(gconstpointer a, gconstpointer b)
{
	return g_utf8_collate((*(BtMenuDev *const *)a)->name, (*(BtMenuDev *const *)b)->name);
}

static void bt_menu_dev_free(gpointer p)
{
	BtMenuDev *d = p;
	g_free(d->path);
	g_free(d->name);
	g_free(d);
}

static void on_bt_menu(GtkWidget *menu, gpointer u)
{
	(void)u;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(menu));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_destroy(k->data);
	g_list_free(kids);
	g_autoptr(GDBusProxy) a = bt_adapter();
	gboolean on = bt_bool(a, "Powered");
	GtkWidget *head = menu_add(menu, on ? "Bluetooth: On" : "Bluetooth: Off", NULL, NULL);
	gtk_widget_set_sensitive(head, FALSE);
	menu_add(menu, on ? "Turn Bluetooth Off" : "Turn Bluetooth On", G_CALLBACK(on_bt_power), NULL);

	/* The devices this Mac has paired, by name. */
	g_autoptr(GPtrArray) devs = g_ptr_array_new_with_free_func(bt_menu_dev_free);
	GList *objs = bt_om ? g_dbus_object_manager_get_objects(bt_om) : NULL;
	for (GList *l = objs; l; l = l->next) {
		g_autoptr(GDBusProxy) d = bt_iface(l->data, BT_DEVICE);
		if (!d || !(bt_bool(d, "Paired") || bt_bool(d, "Bonded")))
			continue;
		BtMenuDev *m = g_new0(BtMenuDev, 1);
		m->path = g_strdup(g_dbus_proxy_get_object_path(d));
		g_autoptr(GVariant) alias = g_dbus_proxy_get_cached_property(d, "Alias");
		m->name = alias ? g_variant_dup_string(alias, NULL) : g_strdup("Device");
		m->connected = bt_bool(d, "Connected");
		m->battery = -1;
		g_autoptr(GDBusProxy) bat = bt_iface(l->data, "org.bluez.Battery1");
		g_autoptr(GVariant) pc = bat ? g_dbus_proxy_get_cached_property(bat, "Percentage") : NULL;
		if (pc && g_variant_is_of_type(pc, G_VARIANT_TYPE_BYTE))
			m->battery = g_variant_get_byte(pc);
		g_autoptr(GDBusProxy) net = bt_iface(l->data, "org.bluez.Network1");
		m->network = net ? bt_bool(net, "Connected") : -1;
		g_ptr_array_add(devs, m);
	}
	g_list_free_full(objs, g_object_unref);
	g_ptr_array_sort(devs, bt_by_name);
	if (devs->len) {
		menu_line(menu);
		GtkWidget *dh = menu_add(menu, "Devices", NULL, NULL);
		gtk_widget_set_sensitive(dh, FALSE);
	}
	for (guint i = 0; i < devs->len; i++) {
		BtMenuDev *d = devs->pdata[i];
		/* Its name, and at its right whether it's connected (or its battery); in its own
		 * menu, connecting or disconnecting. */
		g_autofree char *note = d->connected && d->battery >= 0 ? g_strdup_printf("%d%%", d->battery)
									: g_strdup(d->connected ? "Connected" : "");
		GtkWidget *item = menu_add_keys(menu, d->name, note, NULL, NULL);
		gtk_widget_set_sensitive(item, on);
		GtkWidget *sub = gtk_menu_new();
		if (d->battery >= 0 && d->connected) {
			g_autofree char *b = g_strdup_printf("Battery Level: %d%%", d->battery);
			gtk_widget_set_sensitive(menu_add(sub, b, NULL, NULL), FALSE);
		}
		GtkWidget *act = menu_add(sub, d->connected ? "Disconnect" : "Connect", G_CALLBACK(on_bt_device),
					  d->connected ? "Disconnect" : "Connect");
		g_object_set_data_full(G_OBJECT(act), "path", g_strdup(d->path), g_free);
		if (d->network >= 0) {
			GtkWidget *net = menu_add(sub, d->network ? "Disconnect from Network" : "Connect to Network",
						  G_CALLBACK(on_bt_network), GINT_TO_POINTER(!d->network));
			g_object_set_data_full(G_OBJECT(net), "path", g_strdup(d->path), g_free);
		}
		style_menu(sub);
		gtk_widget_show_all(sub);
		gtk_menu_item_set_submenu(GTK_MENU_ITEM(item), sub);
	}
	menu_line(menu);
	menu_add(menu, "Open Bluetooth Preferences…", G_CALLBACK(on_run), "g4-settings bluetooth");
	gtk_widget_show_all(menu);
}

/* ---- BlueZ coming and going ---- */

static void on_bt_changed(void) { bt_show(); }

static void on_bt_props(GDBusObjectManagerClient *m, GDBusObjectProxy *o, GDBusProxy *p, GVariant *changed,
			GStrv invalidated, gpointer u)
{
	(void)m; (void)o; (void)p; (void)invalidated; (void)u;
	gboolean b;
	if (g_variant_lookup(changed, "Powered", "b", &b) || g_variant_lookup(changed, "Connected", "b", &b))
		bt_show();
}

static void on_bt_manager(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)o; (void)u;
	g_autoptr(GError) e = NULL;
	bt_om = g_dbus_object_manager_client_new_for_bus_finish(res, &e);
	if (!bt_om) {
		g_message("Bluetooth: %s", e->message);
		return;
	}
	g_signal_connect(bt_om, "object-added", G_CALLBACK(on_bt_changed), NULL);
	g_signal_connect(bt_om, "object-removed", G_CALLBACK(on_bt_changed), NULL);
	g_signal_connect(bt_om, "interface-added", G_CALLBACK(on_bt_changed), NULL);
	g_signal_connect(bt_om, "interface-removed", G_CALLBACK(on_bt_changed), NULL);
	g_signal_connect(bt_om, "notify::name-owner", G_CALLBACK(on_bt_changed), NULL);
	g_signal_connect(bt_om, "interface-proxy-properties-changed", G_CALLBACK(on_bt_props), NULL);
	bt_show();
}

/* ~/.asoundrc changed: the sound output did (a USB card, Bluetooth headphones), so the
 * volume keys and the slider take its mixer. */
static void on_asoundrc(GFileMonitor *m, GFile *f, GFile *other, GFileMonitorEvent ev, gpointer u)
{
	(void)m; (void)f; (void)other; (void)u;
	if (ev == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT || ev == G_FILE_MONITOR_EVENT_CREATED ||
	    ev == G_FILE_MONITOR_EVENT_DELETED || ev == G_FILE_MONITOR_EVENT_MOVED_IN || ev == G_FILE_MONITOR_EVENT_RENAMED) {
		mixer_forget();
		read_sound();
		gtk_widget_set_visible(sound_item, volume >= 0);
		gtk_widget_queue_draw(sound_area);
	}
}

static void bluetooth_bar_item(GtkWidget *right)
{
	GtkWidget *menu = gtk_menu_new();
	g_signal_connect(menu, "show", G_CALLBACK(on_bt_menu), NULL);
	menu_add(menu, "Bluetooth", NULL, NULL);
	style_menu(menu);
	bt_area = drawing(17, G_CALLBACK(draw_bluetooth));
	bt_item = bar_item(right, bt_area, menu);
	gtk_widget_show_all(bt_item);
	gtk_widget_set_no_show_all(bt_item, TRUE);
	gtk_widget_hide(bt_item);
	g_dbus_object_manager_client_new_for_bus(G_BUS_TYPE_SYSTEM, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START,
						 BT_SERVICE, "/", NULL, NULL, NULL, NULL, on_bt_manager, NULL);
	bt_agent = bt_agent_new("/org/g4linux/bluetooth/shell", TRUE, NULL);
	if (hardware_test)              /* (the preview's sample volume stays) */
		return;
	g_autofree char *rc = g_build_filename(g_get_home_dir(), ".asoundrc", NULL);
	g_autoptr(GFile) f = g_file_new_for_path(rc);
	asoundrc_watch = g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
	if (asoundrc_watch)
		g_signal_connect(asoundrc_watch, "changed", G_CALLBACK(on_asoundrc), NULL);
}
