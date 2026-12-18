/* SPDX-License-Identifier: GPL-2.0-or-later */
/* web.h: Mail's HTML view, in a module of its own (web.c, g4-mail-web.so) that Mail
 * loads the first time an HTML message is shown, so that it starts without WebKit's
 * libraries (on a G4 their loading took longer than all the rest of Mail's start). */
#pragma once
#include <gtk/gtk.h>

typedef struct MailWeb MailWeb;

/* What the view asks of the message's viewer. */
typedef struct {
	GBytes *(*picture)(gpointer viewer, const char *cid, char **mime);  /* a cid: picture, or NULL */
	void (*open)(GtkWidget *from, const char *uri);                    /* a link clicked */
	void (*fallback)(gpointer viewer);                                 /* no filter: the HTML as text */
} MailWebHooks;

typedef struct {
	MailWeb *(*create)(GtkStack *stack, const MailWebHooks *hooks, gpointer viewer);   /* added to STACK as "html" */
	void (*load)(MailWeb *w, const char *html, gboolean remote_ok);
} MailWebApi;

#define MAIL_WEB_SYMBOL "mail_web_api"
