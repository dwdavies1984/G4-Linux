/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Console (g4-console): G4 Linux's logs, after the Mac's Console. */
#pragma once
#include <gtk/gtk.h>

/* A message: a line of its source's text, with where its parts are. */
typedef struct {
	guint32 start, len;      /* in the source's text */
	guint16 time_at, time_len;   /* the time, where it is in the line (time_len 0: none) */
	guint16 proc_at, proc_len;
	guint16 msg_at;          /* the message, from here to the line's end */
	char level;              /* 'E' error or fault, 'W' warning, 0 */
} Entry;

enum { SRC_FILE, SRC_KERNEL };

typedef struct Source Source;
struct Source {
	char *name, *path;       /* as listed; the file (or "kernel") */
	int kind;
	int section;             /* 0 this Mac's, 1 the log files */
	gboolean locked;         /* only an administrator may read it */
	gboolean elevated;       /* being read through g4-console-read (as root) */
	char *error;             /* why it can't be shown */
	GByteArray *text;
	GArray *entries;         /* Entry */
	guint cleared;           /* (Clear: the messages before this one hidden) */
	guint loaded;            /* (a read finished: the list is whole) */
	/* following it as it grows */
	goffset offset;
	GFileMonitor *monitor;
	guint watch;             /* the kernel's /dev/kmsg, or the helper's output */
	int fd;
	GSubprocess *helper;
	GByteArray *partial;     /* a line not yet ended */
	GCancellable *cancel;
	void (*changed)(Source *s, guint from, gpointer data);   /* messages from `from` on are new (0: all) */
	gpointer data;
};

extern GtkApplication *app;
void add_class(GtkWidget *w, const char *cls);

/* sources.c */
GPtrArray *sources_find(void);                 /* Source*: the logs there are, for the sidebar */
void source_open(Source *s);                   /* read it, then follow it */
void source_close(Source *s);                  /* stop following, and let its text go */
void source_unlock(Source *s);                 /* read it as an administrator (pkexec) */
void source_free(Source *s);
const char *entry_text(Source *s, Entry *e, guint *len);

/* parse.c */
void parse_line(const char *line, guint len, Entry *e);

/* view.c: the messages, a row each, only those in sight drawn */
GtkWidget *logview_new(void);
void logview_set(GtkWidget *v, Source *s, GArray *rows);   /* rows: indices of s->entries shown */
void logview_grew(GtkWidget *v);                           /* rows added at the end */
int logview_selected(GtkWidget *v);                        /* an index of s->entries, or -1 */
void logview_follow(GtkWidget *v);                         /* to the newest, and stay there */
void logview_on_select(GtkWidget *v, void (*cb)(GtkWidget *v, gpointer data), gpointer data);

/* window.c */
GtkWidget *console_window(void);
