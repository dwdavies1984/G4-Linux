/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Wi-Fi: the menu bar's own Wi-Fi window (g4-shell --open wifi) does the work: turning
 * Wi-Fi on and off, the networks this Mac has joined, joining a hidden one. This pane
 * says how Wi-Fi is (from iwd, over D-Bus, as the menu bar asks it) and opens that
 * window, at once when the pane is chosen. */
#define _GNU_SOURCE
#include "settings.h"

#include <string.h>

static GtkWidget *state_label, *detail_label;

static gboolean have_wifi_card(void)
{
	g_autofree char *dir = sys_path("/sys/class/net");
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));) {
		g_autofree char *phy = g_build_filename(dir, n, "phy80211", NULL);
		if (g_file_test(phy, G_FILE_TEST_EXISTS))
			return TRUE;
	}
	return FALSE;
}

static void on_objects(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(o), res, &e);
	if (!state_label)
		return;
	if (!r) {
		gtk_label_set_text(GTK_LABEL(state_label), have_wifi_card() ? "Wi-Fi isn't running" : "No Wi-Fi card");
		gtk_label_set_text(GTK_LABEL(detail_label), have_wifi_card() ? "iwd, which looks after Wi-Fi, isn't answering."
									     : "This Mac has no Wi-Fi card that Linux can use. "
									       "A USB Wi-Fi stick works once plugged in.");
		return;
	}
	/* The station (the card iwd drives): its state, and the network it has joined. */
	g_autoptr(GVariant) objects = g_variant_get_child_value(r, 0);
	GVariantIter it;
	const char *path;
	GVariant *ifaces;
	g_autofree char *state = NULL, *joined = NULL;
	gboolean powered = TRUE, have_device = FALSE;
	g_autoptr(GHashTable) names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	g_variant_iter_init(&it, objects);
	while (g_variant_iter_next(&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
		GVariant *props;
		if ((props = g_variant_lookup_value(ifaces, "net.connman.iwd.Station", NULL))) {
			g_variant_lookup(props, "State", "s", &state);
			g_variant_lookup(props, "ConnectedNetwork", "o", &joined);
			g_variant_unref(props);
		}
		if ((props = g_variant_lookup_value(ifaces, "net.connman.iwd.Device", NULL))) {
			have_device = TRUE;
			g_variant_lookup(props, "Powered", "b", &powered);
			g_variant_unref(props);
		}
		if ((props = g_variant_lookup_value(ifaces, "net.connman.iwd.Network", NULL))) {
			char *name = NULL;
			if (g_variant_lookup(props, "Name", "s", &name))
				g_hash_table_insert(names, g_strdup(path), name);
			g_variant_unref(props);
		}
		g_variant_unref(ifaces);
	}
	const char *net = joined ? g_hash_table_lookup(names, joined) : NULL;
	if (!have_device) {
		gtk_label_set_text(GTK_LABEL(state_label), "No Wi-Fi card");
		gtk_label_set_text(GTK_LABEL(detail_label), "iwd sees no Wi-Fi card. On an AirPort Extreme, the menu bar's Wi-Fi menu "
								 "offers to fetch its firmware.");
	} else if (!powered) {
		gtk_label_set_text(GTK_LABEL(state_label), "Wi-Fi is off");
		gtk_label_set_text(GTK_LABEL(detail_label), "Turn it on in the Wi-Fi window.");
	} else if (net && state && !strcmp(state, "connected")) {
		g_autofree char *s = g_strdup_printf("Connected to “%s”", net);
		gtk_label_set_text(GTK_LABEL(state_label), s);
		gtk_label_set_text(GTK_LABEL(detail_label), "Choose another network from the Wi-Fi menu in the menu bar.");
	} else {
		gtk_label_set_text(GTK_LABEL(state_label), state && !strcmp(state, "connecting") ? "Joining…" : "Not connected");
		gtk_label_set_text(GTK_LABEL(detail_label), "Choose a network from the Wi-Fi menu in the menu bar.");
	}
}

void wifi_shown(void)
{
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
	if (!bus) {
		gtk_label_set_text(GTK_LABEL(state_label), "Wi-Fi isn't available");
		return;
	}
	g_dbus_connection_call(bus, "net.connman.iwd", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", NULL,
			       G_VARIANT_TYPE("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NONE, 3000, NULL, on_objects, NULL);
	g_object_unref(bus);
}

void wifi_activated(void)
{
	shell_open("wifi");
}

static void on_open(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	shell_open("wifi");
}

GtkWidget *wifi_build(void)
{
	GtkWidget *page = page_new();
	GtkWidget *g = group_new(page, NULL);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	gtk_box_pack_start(GTK_BOX(row), gtk_image_new_from_icon_name("network-wireless", GTK_ICON_SIZE_DIALOG), FALSE, FALSE, 0);
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	gtk_widget_set_valign(col, GTK_ALIGN_CENTER);
	state_label = gtk_label_new("Looking…");
	gtk_label_set_xalign(GTK_LABEL(state_label), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(state_label), "g4s-big");
	detail_label = note_new("");
	gtk_box_pack_start(GTK_BOX(col), state_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), detail_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);
	group_add(g, row);
	GtkWidget *open = gtk_button_new_with_label("Wi-Fi Settings…");
	g_signal_connect(open, "clicked", G_CALLBACK(on_open), NULL);
	GtkWidget *r2 = group_row(g, NULL, open);
	gtk_box_pack_start(GTK_BOX(r2), note_new("Wi-Fi on or off, the networks this Mac has joined, and joining a hidden network."),
			   TRUE, TRUE, 0);
	wifi_shown();
	return page;
}
