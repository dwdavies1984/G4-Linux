/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Printers & Scanners, from its module (pane-printers.c, g4-settings-printers.so), loaded the first time the
 * pane is opened: CUPS's library, and the TLS one it brings, aren't loaded at System Settings' start.
 * G4_SETTINGS_PRINTERS_MODULE names another copy (the tests'). Without the module (printing not installed),
 * the pane says so. */
#include "settings.h"

#include <gmodule.h>

#ifndef PRINTERS_MODULE
#define PRINTERS_MODULE "/usr/lib/g4-settings/g4-settings-printers.so"
#endif

static GtkWidget *(*m_build)(void);
static void (*m_shown)(void), (*m_hidden)(void);

static gboolean load(void)
{
	static gboolean tried;
	if (tried)
		return m_build != NULL;
	tried = TRUE;
	const char *path = g_getenv("G4_SETTINGS_PRINTERS_MODULE");
	GModule *m = g_module_open(path && *path ? path : PRINTERS_MODULE, G_MODULE_BIND_LAZY | G_MODULE_BIND_LOCAL);
	if (!m) {
		g_printerr("g4-settings: %s\n", g_module_error());
		return FALSE;
	}
	if (!g_module_symbol(m, "printers_module_build", (gpointer *)&m_build) ||
	    !g_module_symbol(m, "printers_module_shown", (gpointer *)&m_shown) ||
	    !g_module_symbol(m, "printers_module_hidden", (gpointer *)&m_hidden)) {
		g_printerr("g4-settings: %s\n", g_module_error());
		m_build = NULL;
		return FALSE;
	}
	g_module_make_resident(m);
	return TRUE;
}

GtkWidget *printers_build(void)
{
	if (load())
		return m_build();
	GtkWidget *page = page_new();
	GtkWidget *g = group_new(page, NULL);
	group_row(g, "Printing isn’t installed on this Mac.", NULL);
	return page;
}

void printers_shown(void)
{
	if (load())
		m_shown();
}

void printers_hidden(void)
{
	if (load())
		m_hidden();
}
