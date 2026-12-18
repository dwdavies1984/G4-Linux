/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * bt-test: drives BlueZ over D-Bus for scripts/tests/bluetooth-vhci.sh, in the emulated G4
 * (no Python D-Bus there): GLib's GIO only, as System Settings and g4-shell use.
 *
 *   bt-test agent                       BlueZ's default agent, answering everything: yes to
 *                                       codes, 0000 for a PIN; each question on stdout
 *   bt-test power HCI on|off            an adapter's Powered
 *   bt-test discoverable HCI on|off     its Discoverable
 *   bt-test remove HCI ADDRESS          forget a device (unpaired)
 *   bt-test pair HCI ADDRESS            find ADDRESS from HCI (a search), pair, trust
 *   bt-test connect HCI ADDRESS [UUID]  connect it (one profile, if a UUID is given)
 *   bt-test disconnect HCI ADDRESS
 *   bt-test show HCI [ADDRESS]          Powered/Discoverable, or Paired/Trusted/Connected
 *
 *   cc -O2 -o bt-test bt-test.c $(pkg-config --cflags --libs gio-2.0)
 */
#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GDBusConnection *bus;

static char *dev_path(const char *hci, const char *addr)
{
	char *p = g_strdup_printf("/org/bluez/%s/dev_%s", hci, addr);
	for (char *c = p + strlen("/org/bluez/") + strlen(hci); *c; c++)
		if (*c == ':')
			*c = '_';
	return p;
}

static GVariant *call(const char *path, const char *iface, const char *method, GVariant *args, int timeout_ms)
{
	g_autoptr(GError) e = NULL;
	GVariant *r = g_dbus_connection_call_sync(bus, "org.bluez", path, iface, method, args, NULL, G_DBUS_CALL_FLAGS_NONE,
						  timeout_ms, NULL, &e);
	if (!r) {
		fprintf(stderr, "bt-test: %s.%s %s: %s\n", iface, method, path, e->message);
		exit(1);
	}
	return r;
}

static GVariant *get(const char *path, const char *iface, const char *name)
{
	GVariant *r = g_dbus_connection_call_sync(bus, "org.bluez", path, "org.freedesktop.DBus.Properties", "Get",
						  g_variant_new("(ss)", iface, name), G_VARIANT_TYPE("(v)"),
						  G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL);
	if (!r)
		return NULL;
	GVariant *v;
	g_variant_get(r, "(v)", &v);
	g_variant_unref(r);
	return v;
}

static void set_bool(const char *path, const char *iface, const char *name, gboolean v)
{
	g_variant_unref(call(path, "org.freedesktop.DBus.Properties", "Set",
			     g_variant_new("(ssv)", iface, name, g_variant_new_boolean(v)), 10000));
}

static gboolean get_bool(const char *path, const char *iface, const char *name)
{
	g_autoptr(GVariant) v = get(path, iface, name);
	return v && g_variant_get_boolean(v);
}

/* ---- The agent ---- */

static const char AGENT_XML[] =
	"<node><interface name='org.bluez.Agent1'><method name='Release'/>"
	"<method name='RequestPinCode'><arg type='o' direction='in'/><arg type='s' direction='out'/></method>"
	"<method name='DisplayPinCode'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>"
	"<method name='RequestPasskey'><arg type='o' direction='in'/><arg type='u' direction='out'/></method>"
	"<method name='DisplayPasskey'><arg type='o' direction='in'/><arg type='u' direction='in'/><arg type='q' direction='in'/></method>"
	"<method name='RequestConfirmation'><arg type='o' direction='in'/><arg type='u' direction='in'/></method>"
	"<method name='RequestAuthorization'><arg type='o' direction='in'/></method>"
	"<method name='AuthorizeService'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>"
	"<method name='Cancel'/></interface></node>";

static void agent_method(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
			 GVariant *params, GDBusMethodInvocation *inv, gpointer u)
{
	(void)c; (void)sender; (void)path; (void)iface; (void)u;
	g_autofree char *args = g_variant_print(params, FALSE);
	printf("agent: %s %s\n", method, args);
	fflush(stdout);
	if (!strcmp(method, "RequestPinCode"))
		g_dbus_method_invocation_return_value(inv, g_variant_new("(s)", "0000"));
	else if (!strcmp(method, "RequestPasskey"))
		g_dbus_method_invocation_return_value(inv, g_variant_new("(u)", 0));
	else
		g_dbus_method_invocation_return_value(inv, NULL);
}

static int agent(void)
{
	static const GDBusInterfaceVTable vt = {agent_method, NULL, NULL, {0}};
	GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(AGENT_XML, NULL);
	g_dbus_connection_register_object(bus, "/test/agent", info->interfaces[0], &vt, NULL, NULL, NULL);
	g_variant_unref(call("/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
			     g_variant_new("(os)", "/test/agent", "KeyboardDisplay"), 5000));
	g_variant_unref(call("/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent", g_variant_new("(o)", "/test/agent"), 5000));
	printf("agent: registered\n");
	fflush(stdout);
	g_main_loop_run(g_main_loop_new(NULL, FALSE));
	return 0;
}

/* ---- Finding a device: a search until BlueZ has it ---- */

static gboolean have_object(const char *path)
{
	g_autoptr(GVariant) r = call("/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", NULL, 5000);
	g_autoptr(GVariant) objs = g_variant_get_child_value(r, 0);
	g_autoptr(GVariant) found = g_variant_lookup_value(objs, path, NULL);
	return found != NULL;
}

static void find(const char *hci, const char *path)
{
	g_autofree char *ap = g_strdup_printf("/org/bluez/%s", hci);
	if (have_object(path))
		return;
	/* Classic Bluetooth only (as every G4's own module is): a device found over LE would be
	 * paired over LE, which a controller that only made itself discoverable doesn't take. */
	GVariantBuilder f;
	g_variant_builder_init(&f, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&f, "{sv}", "Transport", g_variant_new_string("bredr"));
	g_variant_unref(call(ap, "org.bluez.Adapter1", "SetDiscoveryFilter", g_variant_new("(a{sv})", &f), 5000));
	g_variant_unref(call(ap, "org.bluez.Adapter1", "StartDiscovery", NULL, 5000));
	for (int i = 0; i < 60 && !have_object(path); i++)
		g_usleep(500000);
	g_dbus_connection_call_sync(bus, "org.bluez", ap, "org.bluez.Adapter1", "StopDiscovery", NULL, NULL,
				    G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL);
	if (!have_object(path)) {
		fprintf(stderr, "bt-test: %s didn't find %s\n", hci, path);
		exit(1);
	}
}

int main(int argc, char **argv)
{
	bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
	if (!bus || argc < 2)
		return 2;
	const char *cmd = argv[1];
	if (!strcmp(cmd, "agent"))
		return agent();
	if (argc < 3)
		return 2;
	g_autofree char *ap = g_strdup_printf("/org/bluez/%s", argv[2]);
	g_autofree char *dp = argc > 3 ? dev_path(argv[2], argv[3]) : NULL;
	if (!strcmp(cmd, "power") && argc > 3) {
		set_bool(ap, "org.bluez.Adapter1", "Powered", !strcmp(argv[3], "on"));
	} else if (!strcmp(cmd, "discoverable") && argc > 3) {
		set_bool(ap, "org.bluez.Adapter1", "Discoverable", !strcmp(argv[3], "on"));
	} else if (!strcmp(cmd, "remove") && dp) {
		if (have_object(dp))
			g_variant_unref(call(ap, "org.bluez.Adapter1", "RemoveDevice", g_variant_new("(o)", dp), 10000));
	} else if (!strcmp(cmd, "pair") && dp) {
		find(argv[2], dp);
		g_variant_unref(call(dp, "org.bluez.Device1", "Pair", NULL, 60000));
		set_bool(dp, "org.bluez.Device1", "Trusted", TRUE);
		printf("paired %s\n", argv[3]);
	} else if (!strcmp(cmd, "connect") && dp) {
		if (argc > 4)
			g_variant_unref(call(dp, "org.bluez.Device1", "ConnectProfile", g_variant_new("(s)", argv[4]), 30000));
		else
			g_variant_unref(call(dp, "org.bluez.Device1", "Connect", NULL, 30000));
		printf("connected %s\n", argv[3]);
	} else if (!strcmp(cmd, "disconnect") && dp) {
		g_variant_unref(call(dp, "org.bluez.Device1", "Disconnect", NULL, 30000));
	} else if (!strcmp(cmd, "show")) {
		if (dp)
			printf("Paired=%d Trusted=%d Connected=%d\n", get_bool(dp, "org.bluez.Device1", "Paired"),
			       get_bool(dp, "org.bluez.Device1", "Trusted"), get_bool(dp, "org.bluez.Device1", "Connected"));
		else {
			g_autoptr(GVariant) a = get(ap, "org.bluez.Adapter1", "Address");
			printf("Address=%s Powered=%d Discoverable=%d\n", a ? g_variant_get_string(a, NULL) : "?",
			       get_bool(ap, "org.bluez.Adapter1", "Powered"), get_bool(ap, "org.bluez.Adapter1", "Discoverable"));
		}
	} else {
		return 2;
	}
	return 0;
}
