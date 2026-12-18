#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Stand-ins for BlueZ (org.bluez) and bluez-alsa (org.bluealsa) on a private "system"
bus, to try System Settings' Bluetooth and Sound panes, g4-settingsd's sound following
and g4-shell's Bluetooth item without Bluetooth hardware (scripts/tests/bluetooth-ui.sh).

One adapter, hci0 ("powerbook"), and its devices:
  paired:  "Magic Mouse" (connected, battery 74%), "Headphones" (A2DP; not connected)
  nearby while searching:
           "Phone"     pairs by numeric comparison (RequestConfirmation 123456)
           "Keyboard"  pairs by typing a passkey (DisplayPasskey 654321, then digits typed)
           "Old Mouse" pairs by PIN (RequestPinCode: must answer 0000)
           "Speaker"   pairs with no question (just works)
Pair() asks the agent of whoever called it, else the default agent, as BlueZ does.
Connecting an audio device adds a bluealsa playback PCM; disconnecting takes it away.

A test interface at /test (org.g4linux.Test): State() -> JSON of every device;
IncomingPair(name) -> a device asks to pair (the default agent's RequestConfirmation);
Connect(name) / Disconnect(name) as the device would; Battery(name, percent).

    DBUS_SYSTEM_BUS_ADDRESS=unix:path=... python3 bluez-mock.py
"""
import json
import sys

from gi.repository import Gio, GLib

BUS = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
ADAPTER = "/org/bluez/hci0"
PROPS = "org.freedesktop.DBus.Properties"
OM = "org.freedesktop.DBus.ObjectManager"

XML = {
    OM: """<interface name='org.freedesktop.DBus.ObjectManager'>
        <method name='GetManagedObjects'><arg type='a{oa{sa{sv}}}' direction='out'/></method>
        <signal name='InterfacesAdded'><arg type='o'/><arg type='a{sa{sv}}'/></signal>
        <signal name='InterfacesRemoved'><arg type='o'/><arg type='as'/></signal></interface>""",
    PROPS: """<interface name='org.freedesktop.DBus.Properties'>
        <method name='Get'><arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='out'/></method>
        <method name='GetAll'><arg type='s' direction='in'/><arg type='a{sv}' direction='out'/></method>
        <method name='Set'><arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='in'/></method>
        <signal name='PropertiesChanged'><arg type='s'/><arg type='a{sv}'/><arg type='as'/></signal></interface>""",
    "org.bluez.AgentManager1": """<interface name='org.bluez.AgentManager1'>
        <method name='RegisterAgent'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>
        <method name='UnregisterAgent'><arg type='o' direction='in'/></method>
        <method name='RequestDefaultAgent'><arg type='o' direction='in'/></method></interface>""",
    "org.bluez.Adapter1": """<interface name='org.bluez.Adapter1'>
        <method name='StartDiscovery'/><method name='StopDiscovery'/>
        <method name='RemoveDevice'><arg type='o' direction='in'/></method>
        <method name='SetDiscoveryFilter'><arg type='a{sv}' direction='in'/></method></interface>""",
    "org.bluez.Device1": """<interface name='org.bluez.Device1'>
        <method name='Pair'/><method name='CancelPairing'/><method name='Connect'/><method name='Disconnect'/>
        <method name='ConnectProfile'><arg type='s' direction='in'/></method></interface>""",
    "org.bluez.Battery1": "<interface name='org.bluez.Battery1'/>",
    "org.bluez.Network1": """<interface name='org.bluez.Network1'>
        <method name='Connect'><arg type='s' direction='in'/><arg type='s' direction='out'/></method>
        <method name='Disconnect'/></interface>""",
    "org.bluealsa.PCM1": "<interface name='org.bluealsa.PCM1'/>",
    "org.g4linux.Test": """<interface name='org.g4linux.Test'>
        <method name='State'><arg type='s' direction='out'/></method>
        <method name='IncomingPair'><arg type='s' direction='in'/><arg type='s' direction='out'/></method>
        <method name='Connect'><arg type='s' direction='in'/></method>
        <method name='Disconnect'><arg type='s' direction='in'/></method>
        <method name='Battery'><arg type='s' direction='in'/><arg type='y' direction='in'/></method></interface>""",
}
INFO = {k: Gio.DBusNodeInfo.new_for_xml("<node>%s</node>" % v).interfaces[0] for k, v in XML.items()}

# path -> {interface: {property: GLib.Variant}}
objects = {}
registrations = {}
agents = {}          # sender -> agent path
default_agent = [None]
seq = [0]
pairing = {}         # device path -> how it pairs
log = []


def emit(path, iface, signal, params, sender_path=None):
    BUS.emit_signal(None, sender_path or path, iface, signal, params)


def set_props(path, iface, **kw):
    changed = {}
    for k, v in kw.items():
        objects[path][iface][k] = v
        changed[k] = v
    emit(path, PROPS, "PropertiesChanged", GLib.Variant("(sa{sv}as)", (iface, changed, [])))


def handle_props(path, method, params, inv):
    if method == "Get":
        iface, name = params.unpack()
        v = objects.get(path, {}).get(iface, {}).get(name)
        if v is None:
            inv.return_dbus_error("org.freedesktop.DBus.Error.InvalidArgs", "No such property " + name)
        else:
            inv.return_value(GLib.Variant("(v)", (v,)))
    elif method == "GetAll":
        (iface,) = params.unpack()
        inv.return_value(GLib.Variant("(a{sv})", (objects.get(path, {}).get(iface, {}),)))
    elif method == "Set":
        iface, name, value = params.unpack()
        log.append("Set %s %s %s" % (path, name, value))
        v = GLib.Variant(objects[path][iface][name].get_type_string(), value)
        if path == ADAPTER and name == "Powered" and not value:
            for p, o in list(objects.items()):
                if "org.bluez.Device1" in o and o["org.bluez.Device1"]["Connected"].unpack():
                    disconnect(p)
            set_props(ADAPTER, "org.bluez.Adapter1", Discovering=GLib.Variant("b", False), Discoverable=GLib.Variant("b", False))
        set_props(path, iface, **{name: v})
        inv.return_value(None)


def register(path, ifaces, bus_name_kind="bluez"):
    objects[path] = ifaces
    ids = []
    for iface in list(ifaces) + [PROPS]:
        ids.append(BUS.register_object(path, INFO[iface], on_call, None, None))
    registrations[path] = ids


def unregister(path):
    for i in registrations.pop(path, []):
        BUS.unregister_object(i)
    objects.pop(path, None)


def add_object(path, ifaces):
    register(path, ifaces)
    root = "/org/bluealsa" if path.startswith("/org/bluealsa") else "/"
    emit(root, OM, "InterfacesAdded", GLib.Variant("(oa{sa{sv}})", (path, ifaces)))


def remove_object(path):
    ifaces = list(objects.get(path, {}).keys())
    unregister(path)
    root = "/org/bluealsa" if path.startswith("/org/bluealsa") else "/"
    emit(root, OM, "InterfacesRemoved", GLib.Variant("(oas)", (path, ifaces)))


def dev_path(addr):
    return ADAPTER + "/dev_" + addr.replace(":", "_")


def device(addr, name, icon, paired, connected=False, how="confirm", battery=None, nearby=False, audio=False):
    path = dev_path(addr)
    props = {
        "Address": GLib.Variant("s", addr), "Name": GLib.Variant("s", name), "Alias": GLib.Variant("s", name),
        "Icon": GLib.Variant("s", icon), "Class": GLib.Variant("u", 0x240404 if audio else 0x2580),
        "Paired": GLib.Variant("b", paired), "Bonded": GLib.Variant("b", paired), "Trusted": GLib.Variant("b", paired),
        "Connected": GLib.Variant("b", connected), "Blocked": GLib.Variant("b", False),
        "Adapter": GLib.Variant("o", ADAPTER), "LegacyPairing": GLib.Variant("b", how == "pin"),
        "UUIDs": GLib.Variant("as", ["0000110b-0000-1000-8000-00805f9b34fb"] if audio else ["00001124-0000-1000-8000-00805f9b34fb"]),
    }
    if nearby:
        props["RSSI"] = GLib.Variant("n", -55)
    ifaces = {"org.bluez.Device1": props}
    if battery is not None:
        ifaces["org.bluez.Battery1"] = {"Percentage": GLib.Variant("y", battery)}
    if icon == "phone":        # a phone shares its Internet (PAN's NAP)
        ifaces["org.bluez.Network1"] = {"Connected": GLib.Variant("b", False), "Interface": GLib.Variant("s", ""),
                                        "UUID": GLib.Variant("s", "")}
    pairing[path] = (how, audio)
    return path, ifaces


def pcm_path(dev):
    return dev.replace("/org/bluez", "/org/bluealsa") + "/a2dpsrc/sink"


def connect(path):
    set_props(path, "org.bluez.Device1", Connected=GLib.Variant("b", True))
    if pairing.get(path, ("", False))[1]:
        seq[0] += 1
        add_object(pcm_path(path), {"org.bluealsa.PCM1": {
            "Device": GLib.Variant("o", path), "Sequence": GLib.Variant("u", seq[0]),
            "Transport": GLib.Variant("s", "A2DP-source"), "Mode": GLib.Variant("s", "sink"),
            "Running": GLib.Variant("b", False), "Format": GLib.Variant("q", 0x8210), "Channels": GLib.Variant("y", 2),
            "Sampling": GLib.Variant("u", 44100), "Codec": GLib.Variant("s", "SBC"), "Volume": GLib.Variant("q", 0x7f7f),
            "SoftVolume": GLib.Variant("b", True)}})


def disconnect(path):
    set_props(path, "org.bluez.Device1", Connected=GLib.Variant("b", False))
    if pcm_path(path) in objects:
        remove_object(pcm_path(path))


def by_name(name):
    for p, o in objects.items():
        d = o.get("org.bluez.Device1")
        if d and d["Alias"].unpack() == name:
            return p
    return None


def agent_call(agent, method, args, done):
    sender, path = agent
    BUS.call(sender, path, "org.bluez.Agent1", method, args, None, Gio.DBusCallFlags.NONE, 60000, None,
             lambda c, r, u: done(c, r), None)


def finish_pair(path, inv, error=None):
    if error:
        log.append("Pair %s failed: %s" % (path, error))
        if inv:
            inv.return_dbus_error("org.bluez.Error." + error, error)
        return
    set_props(path, "org.bluez.Device1", Paired=GLib.Variant("b", True), Bonded=GLib.Variant("b", True))
    log.append("Paired " + path)
    if inv:
        inv.return_value(None)


def pair(path, inv, agent):
    how = pairing[path][0]
    if how == "justworks":
        GLib.timeout_add(300, lambda: finish_pair(path, inv) and False)
        return
    if not agent:
        finish_pair(path, inv, "AuthenticationFailed")
        return

    def answered(c, r):
        try:
            out = c.call_finish(r)
        except GLib.Error as e:
            log.append("agent said no: " + e.message)
            finish_pair(path, inv, "AuthenticationRejected" if "Rejected" in e.message else "AuthenticationCanceled")
            return
        if how == "pin" and out.unpack()[0] != "0000":
            finish_pair(path, inv, "AuthenticationFailed")
            return
        finish_pair(path, inv)

    if how == "confirm":
        agent_call(agent, "RequestConfirmation", GLib.Variant("(ou)", (path, 123456)), answered)
    elif how == "pin":
        agent_call(agent, "RequestPinCode", GLib.Variant("(o)", (path,)), answered)
    elif how == "passkey":
        # The keyboard: the code shown, then each digit "typed", then paired.
        agent_call(agent, "DisplayPasskey", GLib.Variant("(ouq)", (path, 654321, 0)), lambda c, r, u=None: None)
        typed = [0]

        def tick():
            typed[0] += 1
            if typed[0] <= 6:
                agent_call(agent, "DisplayPasskey", GLib.Variant("(ouq)", (path, 654321, typed[0])), lambda c, r, u=None: None)
                return True
            finish_pair(path, inv)
            return False
        GLib.timeout_add(700, tick)


def on_call(conn, sender, path, iface, method, params, inv):
    if iface == PROPS:
        return handle_props(path, method, params, inv)
    log.append("%s %s.%s" % (path, iface.split(".")[-1], method))
    if iface == OM:
        root = "/org/bluealsa" if path == "/org/bluealsa" else "/"
        if root == "/":
            objs = {p: o for p, o in objects.items() if p not in ("/", "/test") and not p.startswith("/org/bluealsa")}
        else:
            objs = {p: o for p, o in objects.items() if p.startswith("/org/bluealsa/")}
        return inv.return_value(GLib.Variant("(a{oa{sa{sv}}})", (objs,)))
    if iface == "org.bluez.AgentManager1":
        (agent,) = params.unpack()[:1]
        if method == "RegisterAgent":
            agents[sender] = agent
        elif method == "UnregisterAgent":
            agents.pop(sender, None)
            if default_agent[0] and default_agent[0][0] == sender:
                default_agent[0] = None
        elif method == "RequestDefaultAgent":
            default_agent[0] = (sender, agent)
        return inv.return_value(None)
    if iface == "org.bluez.Adapter1":
        if method == "StartDiscovery":
            set_props(ADAPTER, "org.bluez.Adapter1", Discovering=GLib.Variant("b", True))
            for addr, name, icon, how, audio in (("10:00:00:00:00:01", "Phone", "phone", "confirm", False),
                                                 ("10:00:00:00:00:02", "Keyboard", "input-keyboard", "passkey", False),
                                                 ("10:00:00:00:00:03", "Old Mouse", "input-mouse", "pin", False),
                                                 ("10:00:00:00:00:04", "Speaker", "audio-speakers", "justworks", True)):
                p, ifs = device(addr, name, icon, False, how=how, nearby=True, audio=audio)
                if p not in objects:
                    GLib.timeout_add(400, lambda p=p, ifs=ifs: add_object(p, ifs) and False)
        elif method == "StopDiscovery":
            set_props(ADAPTER, "org.bluez.Adapter1", Discovering=GLib.Variant("b", False))
        elif method == "RemoveDevice":
            (dev,) = params.unpack()
            if pcm_path(dev) in objects:
                remove_object(pcm_path(dev))
            remove_object(dev)
        return inv.return_value(None)
    if iface == "org.bluez.Device1":
        if not objects[ADAPTER]["org.bluez.Adapter1"]["Powered"].unpack():
            return inv.return_dbus_error("org.bluez.Error.NotReady", "Resource Not Ready")
        if method == "Pair":
            agent = (sender, agents[sender]) if sender in agents else default_agent[0]
            return pair(path, inv, agent)
        if method in ("Connect", "ConnectProfile"):
            if not objects[path]["org.bluez.Device1"]["Paired"].unpack():
                return inv.return_dbus_error("org.bluez.Error.Failed", "Not paired")
            connect(path)
        elif method == "Disconnect":
            disconnect(path)
        return inv.return_value(None)
    if iface == "org.bluez.Network1":
        on = method == "Connect"
        set_props(path, iface, Connected=GLib.Variant("b", on), Interface=GLib.Variant("s", "bnep0" if on else ""))
        return inv.return_value(GLib.Variant("(s)", ("bnep0",)) if on else None)
    if iface == "org.g4linux.Test":
        if method == "State":
            st = {"adapter": {k: v.unpack() for k, v in objects[ADAPTER]["org.bluez.Adapter1"].items()},
                  "devices": {o["org.bluez.Device1"]["Alias"].unpack(): dict({k: v.unpack() for k, v in o["org.bluez.Device1"].items()
                                                                            if k in ("Paired", "Trusted", "Connected")},
                                                                           Network=o.get("org.bluez.Network1", {}).get("Connected", GLib.Variant("b", False)).unpack())
                              for o in objects.values() if "org.bluez.Device1" in o},
                  "pcms": [p for p in objects if p.startswith("/org/bluealsa/")],
                  "agents": list(agents.values()), "default_agent": default_agent[0][1] if default_agent[0] else None,
                  "log": log[-30:]}
            return inv.return_value(GLib.Variant("(s)", (json.dumps(st),)))
        (name,) = params.unpack()[:1]
        if method == "IncomingPair":
            p, ifs = device("10:00:00:00:00:09", name, "phone", False, nearby=True)
            if p not in objects:
                add_object(p, ifs)
            if not default_agent[0]:
                return inv.return_value(GLib.Variant("(s)", ("no default agent",)))

            def answered(c, r):
                try:
                    c.call_finish(r)
                    finish_pair(p, None)
                    inv.return_value(GLib.Variant("(s)", ("paired",)))
                except GLib.Error as e:
                    inv.return_value(GLib.Variant("(s)", ("refused: " + e.message,)))
            return agent_call(default_agent[0], "RequestConfirmation", GLib.Variant("(ou)", (p, 222333)), answered)
        p = by_name(name)
        if method == "Connect":
            connect(p)
        elif method == "Disconnect":
            disconnect(p)
        elif method == "Battery":
            set_props(p, "org.bluez.Battery1", Percentage=GLib.Variant("y", params.unpack()[1]))
        return inv.return_value(None)
    inv.return_dbus_error("org.freedesktop.DBus.Error.UnknownMethod", method)


def main():
    register("/", {OM: {}})
    register("/org/bluealsa", {OM: {}})
    register("/org/bluez", {"org.bluez.AgentManager1": {}})
    register("/test", {"org.g4linux.Test": {}})
    register(ADAPTER, {"org.bluez.Adapter1": {
        "Address": GLib.Variant("s", "00:0A:95:00:00:01"), "Name": GLib.Variant("s", "powerbook"),
        "Alias": GLib.Variant("s", "powerbook"), "Powered": GLib.Variant("b", True),
        "Discoverable": GLib.Variant("b", False), "Discovering": GLib.Variant("b", False),
        "Pairable": GLib.Variant("b", True), "DiscoverableTimeout": GLib.Variant("u", 180)}})
    for args in (("20:00:00:00:00:01", "Magic Mouse", "input-mouse", True, True, "confirm", 74),
                 ("20:00:00:00:00:02", "Headphones", "audio-headphones", True, False, "justworks", None)):
        p, ifs = device(*args, audio=args[1] == "Headphones")
        register(p, ifs)
    Gio.bus_own_name_on_connection(BUS, "org.bluez", Gio.BusNameOwnerFlags.NONE, None, None)
    Gio.bus_own_name_on_connection(BUS, "org.bluealsa", Gio.BusNameOwnerFlags.NONE, None, None)
    print("bluez-mock: ready", flush=True)
    GLib.MainLoop().run()


if __name__ == "__main__":
    sys.exit(main())
