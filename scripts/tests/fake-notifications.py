#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A stand-in for the menu bar's notification service (org.freedesktop.Notifications),
for Calendar's alert tests: it writes each notification to a log, one JSON line each,
and, when told to (a file "press" holding "ACTION"), presses that action on the next
notification it gets, as a person clicking a button would.

    fake-notifications.py LOG [PRESS-FILE]
"""
import json
import os
import sys

import gi
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

XML = """<node><interface name='org.freedesktop.Notifications'>
<method name='GetCapabilities'><arg type='as' direction='out'/></method>
<method name='Notify'><arg type='s' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='in'/>
<arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='as' direction='in'/>
<arg type='a{sv}' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='out'/></method>
<method name='CloseNotification'><arg type='u' direction='in'/></method>
<method name='GetServerInformation'><arg type='s' direction='out'/><arg type='s' direction='out'/>
<arg type='s' direction='out'/><arg type='s' direction='out'/></method>
<signal name='NotificationClosed'><arg type='u'/><arg type='u'/></signal>
<signal name='ActionInvoked'><arg type='u'/><arg type='s'/></signal>
</interface></node>"""

log, press = sys.argv[1], (sys.argv[2] if len(sys.argv) > 2 else None)
next_id = [1]


def call(conn, sender, path, iface, method, params, inv):
    if method == "GetCapabilities":
        inv.return_value(GLib.Variant("(as)", (["actions", "body", "body-markup"],)))
    elif method == "GetServerInformation":
        inv.return_value(GLib.Variant("(ssss)", ("fake", "test", "1", "1.2")))
    elif method == "CloseNotification":
        inv.return_value(None)
    elif method == "Notify":
        app, _, icon, summary, body, actions, hints, timeout = params.unpack()
        nid = next_id[0]
        next_id[0] += 1
        with open(log, "a") as f:
            f.write(json.dumps({"id": nid, "app": app, "summary": summary, "body": body, "actions": actions,
                                "timeout": timeout}) + "\n")
        inv.return_value(GLib.Variant("(u)", (nid,)))
        if press and os.path.exists(press):
            action = open(press).read().strip()
            os.unlink(press)
            GLib.timeout_add(300, lambda: conn.emit_signal(None, "/org/freedesktop/Notifications",
                                                           "org.freedesktop.Notifications", "ActionInvoked",
                                                           GLib.Variant("(us)", (nid, action))) and False)


def acquired(conn, name):
    node = Gio.DBusNodeInfo.new_for_xml(XML)
    conn.register_object("/org/freedesktop/Notifications", node.interfaces[0], call, None, None)


Gio.bus_own_name(Gio.BusType.SESSION, "org.freedesktop.Notifications", Gio.BusNameOwnerFlags.NONE,
                 acquired, None, None)
GLib.MainLoop().run()
