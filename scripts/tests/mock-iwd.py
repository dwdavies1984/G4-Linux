#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A stand-in for iwd on the session bus, to try g4-shell's Wi-Fi menu in the
preview without Wi-Fi hardware: three networks in reach; "Kiwi Home" takes the
password "g4linux2026", "Cafe" is open.

    G4_SESSION_ENV=G4_IWD_BUS=session scripts/preview.sh session
    scripts/preview.sh user "DBUS_SESSION_BUS_ADDRESS=... python3 /path/mock-iwd.py"
"""
from gi.repository import Gio, GLib

IWD = "net.connman.iwd"
STATION = "/net/connman/iwd/0/3"
NETS = {  # path: (name, type, signal in 100 * dBm)
    STATION + "/4b69776920486f6d65_psk": ("Kiwi Home", "psk", -5200),
    STATION + "/43616665_open": ("Cafe", "open", -6700),
    STATION + "/4e65696768626f757273_psk": ("Neighbours 5G", "psk", -8300),
}
PASSWORD = "g4linux2026"
state = {"connected": None, "agent": None}

NODES = {
    "/": """<node><interface name='org.freedesktop.DBus.ObjectManager'>
        <method name='GetManagedObjects'><arg type='a{oa{sa{sv}}}' direction='out'/></method></interface></node>""",
    "/net/connman/iwd": """<node><interface name='net.connman.iwd.AgentManager'>
        <method name='RegisterAgent'><arg type='o' direction='in'/></method>
        <method name='UnregisterAgent'><arg type='o' direction='in'/></method></interface></node>""",
    STATION: """<node><interface name='net.connman.iwd.Station'>
        <method name='GetOrderedNetworks'><arg type='a(on)' direction='out'/></method>
        <method name='Scan'/></interface></node>""",
}
NETWORK = """<node><interface name='net.connman.iwd.Network'>
    <method name='Connect'/>
    <property name='Name' type='s' access='read'/><property name='Type' type='s' access='read'/>
    <property name='Connected' type='b' access='read'/></interface></node>"""


def managed():
    objs = {"/net/connman/iwd": {"net.connman.iwd.AgentManager": {}},
            STATION: {"net.connman.iwd.Station": {"State": GLib.Variant("s", "connected" if state["connected"] else "disconnected")}}}
    for path, (name, kind, _) in NETS.items():
        objs[path] = {"net.connman.iwd.Network": {"Name": GLib.Variant("s", name), "Type": GLib.Variant("s", kind),
                                                  "Connected": GLib.Variant("b", path == state["connected"])}}
    return objs


def on_call(conn, sender, path, iface, method, params, inv):
    if method == "GetManagedObjects":
        inv.return_value(GLib.Variant("(a{oa{sa{sv}}})", (managed(),)))
    elif method == "RegisterAgent":
        state["agent"] = (sender, params.unpack()[0])
        print("agent registered by", sender, flush=True)
        inv.return_value(None)
    elif method in ("UnregisterAgent", "Scan"):
        inv.return_value(None)
    elif method == "GetOrderedNetworks":
        inv.return_value(GLib.Variant("(a(on))", ([(p, n[2]) for p, n in NETS.items()],)))
    elif method == "Connect":
        name, kind, _ = NETS[path]
        if kind == "open":
            state["connected"] = path
            print("joined", name, flush=True)
            return inv.return_value(None)
        if not state["agent"]:
            return inv.return_dbus_error("net.connman.iwd.NoAgent", "No agent")
        owner, agent = state["agent"]

        def answered(c, res):
            try:
                password = c.call_finish(res).unpack()[0]
            except GLib.Error:
                print("password cancelled", flush=True)
                return inv.return_dbus_error("net.connman.iwd.Aborted", "Cancelled")
            if password == PASSWORD:
                state["connected"] = path
                print("joined", name, flush=True)
                inv.return_value(None)
            else:
                print("wrong password for", name, flush=True)
                inv.return_dbus_error("net.connman.iwd.Failed", "Operation failed")

        conn.call(owner, agent, "net.connman.iwd.Agent", "RequestPassphrase", GLib.Variant("(o)", (path,)),
                  GLib.VariantType("(s)"), Gio.DBusCallFlags.NONE, 120000, None, answered)


def get_property(conn, sender, path, iface, prop):
    name, kind, _ = NETS[path]
    return {"Name": GLib.Variant("s", name), "Type": GLib.Variant("s", kind),
            "Connected": GLib.Variant("b", path == state["connected"])}[prop]


bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
for path, xml in NODES.items():
    bus.register_object(path, Gio.DBusNodeInfo.new_for_xml(xml).interfaces[0], on_call, None, None)
for path in NETS:
    bus.register_object(path, Gio.DBusNodeInfo.new_for_xml(NETWORK).interfaces[0], on_call, get_property, None)
Gio.bus_own_name_on_connection(bus, IWD, Gio.BusNameOwnerFlags.NONE, None, None)
print("stand-in iwd is up", flush=True)
GLib.MainLoop().run()
