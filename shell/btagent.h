/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * btagent.h: G4 Linux's Bluetooth pairing agent, BlueZ's org.bluez.Agent1, in GLib's own
 * D-Bus (GIO) and GTK 3: no other library. The same file is in shell/ (g4-shell, whose
 * agent is BlueZ's default: a device that asks to pair, a keyboard that shows a code) and
 * apps/settings/ (System Settings' Bluetooth pane, whose own agent answers the pairing it
 * starts, as sheets on its window): keep the two the same.
 *
 * What it asks, in the Mac's words:
 *   RequestConfirmation   "Does “Phone” show the code 123456?"           Cancel / Pair
 *   RequestAuthorization  "“Phone” wants to pair with this Mac."           Cancel / Pair
 *   RequestPinCode        a field for the code (older devices: 0000 is usual)
 *   RequestPasskey        a field for the six digits the device shows
 *   DisplayPinCode        "Type 1234 on “Keyboard”, then press Return."   (closes once paired)
 *   DisplayPasskey        the same, each digit lit as it's typed
 *   AuthorizeService      a paired device's are allowed; another's asked
 * Cancel (the device gave up, or timed out) takes the question away. A device paired
 * through this agent is trusted, as on the Mac: it reconnects by itself, before anyone
 * has logged in too.
 *
 *   BtAgent *a = bt_agent_new("/org/g4linux/bluetooth/shell", TRUE, parent_fn);
 *   ... bt_agent_free(a);
 * parent_fn returns the window a question hangs on as a sheet, or NULL for a window of
 * its own (the menu bar's). The agent registers itself whenever bluetoothd is on the
 * system bus, again if bluetoothd restarts.
 */
#pragma once

#include <gtk/gtk.h>
#include <string.h>

#define BT_SERVICE "org.bluez"
#define BT_AGENT_IFACE "org.bluez.Agent1"
#define BT_ERR_REJECTED "org.bluez.Error.Rejected"
#define BT_ERR_CANCELED "org.bluez.Error.Canceled"

typedef GtkWindow *(*BtParentFn)(void);

typedef struct {
	GDBusConnection *bus;
	char *path;
	gboolean as_default;
	BtParentFn parent;
	guint object_id, watch_id, props_sub;
	gboolean registered;
	/* The question showing (one at a time: BlueZ asks one per pairing). */
	GDBusMethodInvocation *inv;
	char *method, *device;
	GtkWidget *dialog, *entry, *code_label;
	guint32 passkey;
	gboolean digits;                /* the entry takes a passkey (six digits) */
	GHashTable *ours;               /* devices we answered for: trusted once paired */
} BtAgent;

static const char BT_AGENT_XML[] =
	"<node><interface name='org.bluez.Agent1'>"
	"<method name='Release'/>"
	"<method name='RequestPinCode'><arg type='o' direction='in'/><arg type='s' direction='out'/></method>"
	"<method name='DisplayPinCode'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>"
	"<method name='RequestPasskey'><arg type='o' direction='in'/><arg type='u' direction='out'/></method>"
	"<method name='DisplayPasskey'><arg type='o' direction='in'/><arg type='u' direction='in'/><arg type='q' direction='in'/></method>"
	"<method name='RequestConfirmation'><arg type='o' direction='in'/><arg type='u' direction='in'/></method>"
	"<method name='RequestAuthorization'><arg type='o' direction='in'/></method>"
	"<method name='AuthorizeService'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>"
	"<method name='Cancel'/>"
	"</interface></node>";

/* A device's property, read at once (bluetoothd is waiting on us, not we on it). */
static GVariant *bt_device_prop(GDBusConnection *bus, const char *device, const char *iface, const char *name)
{
	GVariant *r = g_dbus_connection_call_sync(bus, BT_SERVICE, device, "org.freedesktop.DBus.Properties", "Get",
						  g_variant_new("(ss)", iface, name), G_VARIANT_TYPE("(v)"),
						  G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
	if (!r)
		return NULL;
	GVariant *v = NULL;
	g_variant_get(r, "(v)", &v);
	g_variant_unref(r);
	return v;
}

/* What people call it: its alias (its own name unless renamed), else its address. */
static char *bt_device_name(GDBusConnection *bus, const char *device)
{
	GVariant *v = bt_device_prop(bus, device, "org.bluez.Device1", "Alias");
	char *name = v && g_variant_is_of_type(v, G_VARIANT_TYPE_STRING) && *g_variant_get_string(v, NULL)
			     ? g_variant_dup_string(v, NULL)
			     : NULL;
	if (v)
		g_variant_unref(v);
	if (!name) {
		const char *dev = strrchr(device, '/');
		name = g_strdup(dev && g_str_has_prefix(dev, "/dev_") ? dev + 5 : "a device");
		for (char *c = name; *c; c++)
			if (*c == '_')
				*c = ':';
	}
	return name;
}

static void bt_set_trusted(GDBusConnection *bus, const char *device)
{
	g_dbus_connection_call(bus, BT_SERVICE, device, "org.freedesktop.DBus.Properties", "Set",
			       g_variant_new("(ssv)", "org.bluez.Device1", "Trusted", g_variant_new_boolean(TRUE)), NULL,
			       G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

/* ---- The question on screen ---- */

static void bt_agent_close(BtAgent *a)
{
	if (a->dialog) {
		GtkWidget *d = a->dialog;
		a->dialog = NULL;
		gtk_widget_destroy(d);
	}
	a->entry = a->code_label = NULL;
	a->digits = FALSE;
	g_clear_pointer(&a->method, g_free);
	g_clear_pointer(&a->device, g_free);
}

/* Answer BlueZ (if it's still waiting) and close the question. */
static void bt_agent_reply(BtAgent *a, GVariant *value, const char *error)
{
	GDBusMethodInvocation *inv = a->inv;
	a->inv = NULL;
	if (inv) {
		if (error)
			g_dbus_method_invocation_return_dbus_error(inv, error, "Not paired");
		else
			g_dbus_method_invocation_return_value(inv, value);
	} else if (value) {
		g_variant_unref(g_variant_ref_sink(value));
	}
	bt_agent_close(a);
}

/* The digits of a code, each spaced, those typed so far dark and the rest dim. */
static void bt_code_markup(GtkWidget *label, const char *code, int typed)
{
	GString *m = g_string_new("<span size='xx-large' font_features='tnum' letter_spacing='6000'>");
	for (int i = 0; code[i]; i++) {
		char c[2] = {code[i], 0};
		g_autofree char *esc = g_markup_escape_text(c, -1);
		if (typed >= 0 && i >= typed)
			g_string_append_printf(m, "<span alpha='40%%'>%s</span>", esc);
		else
			g_string_append(m, esc);
	}
	g_string_append(m, "</span>");
	gtk_label_set_markup(GTK_LABEL(label), m->str);
	g_string_free(m, TRUE);
}

static void bt_on_response(GtkDialog *d, int response, gpointer u)
{
	BtAgent *a = u;
	(void)d;
	if (!a->method)
		return;
	const char *m = a->method;
	if (!strcmp(m, "DisplayPinCode") || !strcmp(m, "DisplayPasskey")) {
		/* (Answered already.) Cancel stops the pairing itself. */
		if (response != GTK_RESPONSE_OK && a->device)
			g_dbus_connection_call(a->bus, BT_SERVICE, a->device, "org.bluez.Device1", "CancelPairing", NULL, NULL,
					       G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
		bt_agent_close(a);
		return;
	}
	if (response != GTK_RESPONSE_OK) {
		bt_agent_reply(a, NULL, BT_ERR_REJECTED);
		return;
	}
	if (a->device)
		g_hash_table_add(a->ours, g_strdup(a->device));
	if (!strcmp(m, "RequestPinCode")) {
		const char *pin = gtk_entry_get_text(GTK_ENTRY(a->entry));
		bt_agent_reply(a, g_variant_new("(s)", pin), NULL);
	} else if (!strcmp(m, "RequestPasskey")) {
		guint32 key = (guint32)g_ascii_strtoull(gtk_entry_get_text(GTK_ENTRY(a->entry)), NULL, 10);
		bt_agent_reply(a, g_variant_new("(u)", key), NULL);
	} else {
		bt_agent_reply(a, g_variant_new("()"), NULL);
	}
}

/* Only what a code can hold: digits for a passkey, up to 6; a PIN, 1 to 16 characters. */
static void bt_on_entry_changed(GtkEditable *e, gpointer u)
{
	BtAgent *a = u;
	const char *t = gtk_entry_get_text(GTK_ENTRY(e));
	gboolean ok = *t != '\0';
	if (a->digits)
		for (const char *c = t; *c; c++)
			ok = ok && g_ascii_isdigit(*c);
	if (a->dialog)
		gtk_dialog_set_response_sensitive(GTK_DIALOG(a->dialog), GTK_RESPONSE_OK, ok);
}

/* A question: a sheet on the parent's window when there is one, else an alert of its
 * own in the middle of the screen, above the rest (the menu bar's). */
static GtkWidget *bt_dialog(BtAgent *a, const char *title, const char *detail, const char *cancel, const char *ok)
{
	GtkWindow *parent = a->parent ? a->parent() : NULL;
	GtkWidget *d = gtk_message_dialog_new(parent, parent ? GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT : 0,
					      GTK_MESSAGE_OTHER, GTK_BUTTONS_NONE, "%s", title);
	if (detail)
		gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", detail);
	/* The Bluetooth picture on the left, as the Mac's alert has it. */
	GtkWidget *row = gtk_widget_get_parent(gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(d)));
	if (GTK_IS_BOX(row)) {
		GtkWidget *img = gtk_image_new_from_icon_name("bluetooth", GTK_ICON_SIZE_DIALOG);
		gtk_image_set_pixel_size(GTK_IMAGE(img), 56);
		gtk_widget_set_valign(img, GTK_ALIGN_START);
		gtk_box_pack_start(GTK_BOX(row), img, FALSE, FALSE, 0);
		gtk_box_reorder_child(GTK_BOX(row), img, 0);
		gtk_widget_show(img);
	}
	gtk_window_set_title(GTK_WINDOW(d), "Bluetooth Pairing Request");
	if (!parent) {
		gtk_window_set_position(GTK_WINDOW(d), GTK_WIN_POS_CENTER);
		gtk_window_set_keep_above(GTK_WINDOW(d), TRUE);
		gtk_window_set_urgency_hint(GTK_WINDOW(d), TRUE);
	}
	if (cancel)
		gtk_dialog_add_button(GTK_DIALOG(d), cancel, GTK_RESPONSE_CANCEL);
	if (ok) {
		GtkWidget *b = gtk_dialog_add_button(GTK_DIALOG(d), ok, GTK_RESPONSE_OK);
		gtk_style_context_add_class(gtk_widget_get_style_context(b), "suggested-action");
		gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	}
	g_signal_connect(d, "response", G_CALLBACK(bt_on_response), a);
	a->dialog = d;
	return d;
}

static GtkWidget *bt_dialog_area(GtkWidget *d)
{
	return gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(d));
}

/* ---- Agent1's methods ---- */

static void bt_agent_method(GDBusConnection *bus, const char *sender, const char *path, const char *iface,
			    const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer u)
{
	BtAgent *a = u;
	(void)sender; (void)path; (void)iface;
	if (!strcmp(method, "Release")) {
		a->registered = FALSE;
		g_dbus_method_invocation_return_value(inv, NULL);
		return;
	}
	if (!strcmp(method, "Cancel")) {
		/* The device gave up, or BlueZ timed us out: no answer is wanted now. */
		if (a->inv)
			bt_agent_reply(a, NULL, BT_ERR_CANCELED);
		else
			bt_agent_close(a);
		g_dbus_method_invocation_return_value(inv, NULL);
		return;
	}
	const char *device = NULL;
	g_variant_get_child(params, 0, "&o", &device);
	if (!strcmp(method, "AuthorizeService")) {
		/* A paired (or trusted) device's own services: yes, as the Mac does. Another's
		 * would have to pair first; BlueZ asks only for those not trusted. */
		GVariant *p = bt_device_prop(bus, device, "org.bluez.Device1", "Paired");
		gboolean paired = p && g_variant_get_boolean(p);
		if (p)
			g_variant_unref(p);
		if (paired) {
			bt_set_trusted(bus, device);
			g_dbus_method_invocation_return_value(inv, NULL);
		} else {
			g_dbus_method_invocation_return_dbus_error(inv, BT_ERR_REJECTED, "Not paired");
		}
		return;
	}
	/* A keyboard's code shown already, a digit more typed on it: lit, in place. */
	if (!strcmp(method, "DisplayPasskey") && a->dialog && a->code_label && !a->inv && a->device &&
	    !strcmp(a->device, device) && !g_strcmp0(a->method, method)) {
		guint32 key;
		guint16 entered;
		g_variant_get(params, "(&ouq)", NULL, &key, &entered);
		g_autofree char *code = g_strdup_printf("%06u", key);
		bt_code_markup(a->code_label, code, entered);
		g_dbus_method_invocation_return_value(inv, NULL);
		return;
	}
	/* A new question while one shows: the old one is over. */
	if (a->inv || a->dialog)
		bt_agent_reply(a, NULL, BT_ERR_CANCELED);
	g_autofree char *name = bt_device_name(bus, device);
	a->method = g_strdup(method);
	a->device = g_strdup(device);
	GtkWidget *d = NULL;
	if (!strcmp(method, "RequestConfirmation")) {
		guint32 key;
		g_variant_get(params, "(&ou)", NULL, &key);
		g_autofree char *t = g_strdup_printf("Pair with “%s”?", name);
		d = bt_dialog(a, t, "Make sure the code below is the one the device shows, then click Pair.", "Cancel", "Pair");
		a->code_label = gtk_label_new(NULL);
		g_autofree char *code = g_strdup_printf("%06u", key);
		bt_code_markup(a->code_label, code, -1);
		gtk_box_pack_start(GTK_BOX(bt_dialog_area(d)), a->code_label, FALSE, FALSE, 6);
		a->inv = inv;
	} else if (!strcmp(method, "RequestAuthorization")) {
		g_autofree char *t = g_strdup_printf("“%s” wants to pair with this Mac.", name);
		d = bt_dialog(a, t, "Pair only with a device you know.", "Cancel", "Pair");
		a->inv = inv;
	} else if (!strcmp(method, "RequestPinCode") || !strcmp(method, "RequestPasskey")) {
		gboolean pin = !strcmp(method, "RequestPinCode");
		g_autofree char *t = g_strdup_printf("Enter the code for “%s”", name);
		d = bt_dialog(a, t,
			      pin ? "Type the code the device shows, or the one in its instructions (often 0000 or 1234). "
				    "A device with keys of its own may ask you to type the same code on it."
				  : "Type the six digits the device shows.",
			      "Cancel", "Pair");
		a->digits = !pin;
		a->entry = gtk_entry_new();
		gtk_entry_set_max_length(GTK_ENTRY(a->entry), pin ? 16 : 6);
		gtk_entry_set_activates_default(GTK_ENTRY(a->entry), TRUE);
		if (!pin)
			gtk_entry_set_input_purpose(GTK_ENTRY(a->entry), GTK_INPUT_PURPOSE_DIGITS);
		g_signal_connect(a->entry, "changed", G_CALLBACK(bt_on_entry_changed), a);
		gtk_box_pack_start(GTK_BOX(bt_dialog_area(d)), a->entry, FALSE, FALSE, 6);
		gtk_dialog_set_response_sensitive(GTK_DIALOG(d), GTK_RESPONSE_OK, FALSE);
		a->inv = inv;
	} else if (!strcmp(method, "DisplayPinCode") || !strcmp(method, "DisplayPasskey")) {
		g_autofree char *code = NULL;
		int typed = -1;
		if (!strcmp(method, "DisplayPinCode")) {
			const char *pin;
			g_variant_get(params, "(&o&s)", NULL, &pin);
			code = g_strdup(pin);
		} else {
			guint32 key;
			guint16 entered;
			g_variant_get(params, "(&ouq)", NULL, &key, &entered);
			code = g_strdup_printf("%06u", key);
			typed = entered;
		}
		g_autofree char *t = g_strdup_printf("Type this code on “%s”, then press Return.", name);
		d = bt_dialog(a, t, "The keyboard pairs once the code and Return have been typed on it.", "Cancel", NULL);
		a->code_label = gtk_label_new(NULL);
		bt_code_markup(a->code_label, code, typed);
		gtk_box_pack_start(GTK_BOX(bt_dialog_area(d)), a->code_label, FALSE, FALSE, 6);
		g_hash_table_add(a->ours, g_strdup(device));
		/* Shown, and answered at once: it closes when the device is paired (bt_on_props). */
		g_dbus_method_invocation_return_value(inv, NULL);
	} else {
		g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", method);
		bt_agent_close(a);
		return;
	}
	gtk_widget_show_all(d);
	gtk_window_present(GTK_WINDOW(d));
	if (a->entry)
		gtk_widget_grab_focus(a->entry);
}

/* A device paired: trusted if we answered for it; the code on screen for it goes. */
static void bt_on_props(GDBusConnection *bus, const char *sender, const char *path, const char *iface,
			const char *signal, GVariant *params, gpointer u)
{
	BtAgent *a = u;
	(void)sender; (void)iface; (void)signal;
	const char *which;
	g_autoptr(GVariant) changed = NULL;
	g_variant_get(params, "(&s@a{sv}@as)", &which, &changed, NULL);
	if (strcmp(which, "org.bluez.Device1"))
		return;
	gboolean paired;
	if (!g_variant_lookup(changed, "Paired", "b", &paired) || !paired)
		return;
	if (g_hash_table_remove(a->ours, path))
		bt_set_trusted(bus, path);
	if (a->device && !strcmp(a->device, path) && !a->inv)
		bt_agent_close(a);
}

/* ---- Registering with BlueZ ---- */

static void bt_on_registered(GObject *o, GAsyncResult *res, gpointer u)
{
	BtAgent *a = u;
	g_autoptr(GError) e = NULL;
	g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(o), res, &e);
	if (!r) {
		g_message("Bluetooth agent: %s", e->message);
		return;
	}
	a->registered = TRUE;
	if (a->as_default)
		g_dbus_connection_call(a->bus, BT_SERVICE, "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent",
				       g_variant_new("(o)", a->path), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

static void bt_on_bluez(GDBusConnection *bus, const char *name, const char *owner, gpointer u)
{
	BtAgent *a = u;
	(void)bus; (void)name; (void)owner;
	/* "KeyboardDisplay": a Mac has a screen and a keyboard, so every kind of pairing works. */
	g_dbus_connection_call(a->bus, BT_SERVICE, "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
			       g_variant_new("(os)", a->path, "KeyboardDisplay"), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL,
			       bt_on_registered, a);
}

static void bt_on_bluez_gone(GDBusConnection *bus, const char *name, gpointer u)
{
	BtAgent *a = u;
	(void)bus; (void)name;
	a->registered = FALSE;
	if (a->inv || a->dialog)
		bt_agent_reply(a, NULL, BT_ERR_CANCELED);
}

static BtAgent *bt_agent_new(const char *path, gboolean as_default, BtParentFn parent)
{
	static const GDBusInterfaceVTable vtable = {bt_agent_method, NULL, NULL, {0}};
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
	if (!bus)
		return NULL;
	BtAgent *a = g_new0(BtAgent, 1);
	a->bus = bus;
	a->path = g_strdup(path);
	a->as_default = as_default;
	a->parent = parent;
	a->ours = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(BT_AGENT_XML, NULL);
	a->object_id = g_dbus_connection_register_object(bus, path, info->interfaces[0], &vtable, a, NULL, NULL);
	g_dbus_node_info_unref(info);
	a->props_sub = g_dbus_connection_signal_subscribe(bus, BT_SERVICE, "org.freedesktop.DBus.Properties",
							  "PropertiesChanged", NULL, "org.bluez.Device1",
							  G_DBUS_SIGNAL_FLAGS_NONE, bt_on_props, a, NULL);
	a->watch_id = g_bus_watch_name_on_connection(bus, BT_SERVICE, G_BUS_NAME_WATCHER_FLAGS_NONE, bt_on_bluez,
						     bt_on_bluez_gone, a, NULL);
	return a;
}

G_GNUC_UNUSED static void bt_agent_free(BtAgent *a)
{
	if (!a)
		return;
	if (a->inv || a->dialog)
		bt_agent_reply(a, NULL, BT_ERR_CANCELED);
	if (a->registered)
		g_dbus_connection_call(a->bus, BT_SERVICE, "/org/bluez", "org.bluez.AgentManager1", "UnregisterAgent",
				       g_variant_new("(o)", a->path), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
	g_bus_unwatch_name(a->watch_id);
	g_dbus_connection_signal_unsubscribe(a->bus, a->props_sub);
	g_dbus_connection_unregister_object(a->bus, a->object_id);
	g_hash_table_destroy(a->ours);
	g_free(a->path);
	g_object_unref(a->bus);
	g_free(a);
}
