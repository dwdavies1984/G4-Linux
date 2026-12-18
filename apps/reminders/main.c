/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-reminders: G4 Linux's Reminders.
 *
 *   g4-reminders              the Reminders window (the one already open, if there is one)
 *   g4-reminders --show UID   opened at that reminder (its alert's "Show")
 *   g4-reminders --daemon     the alerts, with no window: started with the session
 *
 * The daemon is settled before GTK starts, so it costs no more than GLib and libical. */
#include "reminders.h"

#include <string.h>

int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--daemon")) {
			g_set_prgname("g4-reminders");
			return reminder_alerts_daemon();
		}
	return reminders_app_run(argc, argv);
}
