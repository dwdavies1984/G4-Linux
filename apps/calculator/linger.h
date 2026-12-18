/* SPDX-License-Identifier: GPL-2.0-or-later */
/* linger.h: staying open a while after the last window closes, as a Mac's apps do, so
 * the next window opens at once (on a G4, a fresh start takes a second or two of GTK
 * starting again; a window from a running app, under half a second).
 *
 * When the last window closes the app holds itself open for five minutes, then quits by
 * its own Quit. It goes sooner if memory runs low: looked at when the last window closes
 * and once a minute while waiting, and at no other time (no timer runs otherwise). A
 * new window ends the wait. Quit itself (Ctrl-Q, the menu bar, the Dock) quits at once.
 * A second copy (the NO_UNIQUE switch, or no session bus) quits with its last window,
 * as before: no later start would find it.
 *
 * It also gives the app a "quit" action (app.quit on the session bus), so the Dock can
 * quit it when it has no window to close. That action is the app's own Quit where it
 * has one (Notes, Stickies and Text: they save or ask about unsaved changes first);
 * otherwise it asks each window to close, as its close button would, and the app
 * quits once the last has gone, without waiting. An app's own Quit must end the app
 * (g_application_quit), not just close its windows, or it would stay a while.
 *
 * The same file is in each app that lingers (calculator, notes, stickies, text): each
 * is packed from its own folder.
 *
 *   G4_NO_LINGER=1         quit with the last window, as before
 *   G4_LINGER_SECONDS=N    wait N seconds, not 300 (for tests); looked at every N/5 s
 *   G4_LINGER_LOW_KB=N     "low": less than N kB available (for tests) */
#pragma once

#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>

static struct {
	GtkApplication *app;
	void (*quit)(void);     /* the app's own Quit, or NULL: g_application_quit */
	guint timer;
	int left;               /* looks left before it goes */
	gboolean held;
	gboolean quitting;      /* asked to quit: go with the last window, not after it */
} linger;

/* Little memory left: under a tenth of the Mac's, or 48 MB, available (MemAvailable). */
static gboolean linger_memory_low(void)
{
	FILE *f = fopen("/proc/meminfo", "r");
	if (!f)
		return FALSE;
	char line[128];
	long total = 0, avail = -1, v;
	while (fgets(line, sizeof line, f)) {
		if (sscanf(line, "MemTotal: %ld", &v) == 1)
			total = v;
		else if (sscanf(line, "MemAvailable: %ld", &v) == 1)
			avail = v;
	}
	fclose(f);
	const char *low = g_getenv("G4_LINGER_LOW_KB");
	long limit = low ? atol(low) : MAX(48 * 1024, total / 10);
	return avail >= 0 && avail < limit;
}

static void linger_quit(void)
{
	if (linger.quit)
		linger.quit();
	else
		g_application_quit(G_APPLICATION(linger.app));
}

static void linger_stop(void)
{
	if (linger.timer)
		g_source_remove(linger.timer);
	linger.timer = 0;
	if (linger.held) {
		linger.held = FALSE;
		g_application_release(G_APPLICATION(linger.app));
	}
}

static gboolean linger_tick(gpointer u)
{
	(void)u;
	if (--linger.left > 0 && !linger_memory_low())
		return G_SOURCE_CONTINUE;
	linger.timer = 0;
	linger_quit();
	linger_stop();
	return G_SOURCE_REMOVE;
}

static void linger_on_removed(GtkApplication *app, GtkWindow *w, gpointer u)
{
	(void)w;
	(void)u;
	if (gtk_application_get_windows(app) || linger.held)
		return;
	if (linger.quitting || linger_memory_low()) {
		linger_quit();
		return;
	}
	const char *s = g_getenv("G4_LINGER_SECONDS");
	int secs = s && atoi(s) > 0 ? atoi(s) : 300;
	linger.left = 5;
	g_application_hold(G_APPLICATION(app));
	linger.held = TRUE;
	linger.timer = g_timeout_add_seconds(MAX(1, secs / 5), linger_tick, NULL);
}

static void linger_on_added(GtkApplication *app, GtkWindow *w, gpointer u)
{
	(void)app;
	(void)w;
	(void)u;
	linger.quitting = FALSE;        /* (a new window: someone is using it after all) */
	linger_stop();
}

static void linger_on_quit_action(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)a;
	(void)p;
	(void)u;
	if (linger.quit) {
		linger_stop();
		linger.quit();
		return;
	}
	GList *open = g_list_copy(gtk_application_get_windows(linger.app));
	if (!open) {
		linger_stop();
		linger_quit();
		return;
	}
	linger.quitting = TRUE;
	for (GList *l = open; l; l = l->next)
		gtk_window_close(l->data);
	g_list_free(open);
}

/* Before g_application_run. QUIT: the app's own Quit (NULL: g_application_quit). */
static void linger_install(GtkApplication *app, void (*quit)(void))
{
	linger.app = app;
	linger.quit = quit;
	if (!g_action_map_lookup_action(G_ACTION_MAP(app), "quit")) {
		GSimpleAction *a = g_simple_action_new("quit", NULL);
		g_signal_connect(a, "activate", G_CALLBACK(linger_on_quit_action), NULL);
		g_action_map_add_action(G_ACTION_MAP(app), G_ACTION(a));
		g_object_unref(a);
	}
	if (g_getenv("G4_NO_LINGER") || (g_application_get_flags(G_APPLICATION(app)) & G_APPLICATION_NON_UNIQUE))
		return;
	g_signal_connect(app, "window-added", G_CALLBACK(linger_on_added), NULL);
	g_signal_connect_after(app, "window-removed", G_CALLBACK(linger_on_removed), NULL);
}
