/* SPDX-License-Identifier: GPL-2.0-or-later */
/* reminder-alerts.h: Reminders' alerts, for a daemon that wants to give them.
 *
 * G4 Linux's reminders say when they're due through the desktop's notifications. One
 * program in the session does it: g4-reminders --daemon on its own, or a daemon that
 * links this library (pkg-config g4-reminders), such as Calendar's, so that one
 * daemon serves both. Whichever starts first takes the bus name
 * org.g4linux.ReminderAlerts; the other leaves the reminders to it.
 *
 * What has been said is kept in ~/.local/state/g4linux/reminders.ini, so a reminder
 * is said once whichever program says it. Needs GIO's main loop and libical. */
#pragma once

#include <gio/gio.h>

/* Start giving reminders' alerts, on this connection to the session bus (the caller's
 * main loop runs them). If another program already gives them, this does nothing. */
void reminder_alerts_start(GDBusConnection *session_bus);

/* g4-reminders --daemon: the alerts on their own, until the session ends. */
int reminder_alerts_daemon(void);
