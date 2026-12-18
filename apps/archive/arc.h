/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Archive Utility: G4 Linux's archive expander and compressor, after the Mac's.
 *
 * Open an archive and it is expanded beside itself, into a folder named after it
 * (numbered if that name is taken); compress a file, a folder or several, and a .zip
 * appears beside them. There is no window to work in: only a small progress window,
 * shown when a job takes more than half a second, with a Stop button for each job.
 *
 *   main.c     the command line, one running copy for every job, the Open dialog
 *   jobs.c     the work, in threads: libarchive, macarc.c (the classic Mac's
 *              archives and disks), The Unarchiver's unar (StuffIt X), 7-Zip
 *              (modern disk images), names in old encodings
 *   macarc.c   StuffIt, Compact Pro, BinHex, MacBinary, AppleSingle, HFS images
 *   macdecomp.c  their decompressors (ported from XADMaster, LGPL-2.1+)
 *   window.c   the progress window, password questions and error messages
 *
 * Everything is expanded into a hidden folder beside the archive first and moved
 * into place at the end, so a job that is stopped or fails leaves nothing behind. */
#pragma once

#include <gtk/gtk.h>

#define ARC_APP_ID "org.g4linux.ArchiveUtility"
#define ARC_VERSION "1.0"

extern GtkApplication *arc_app;

typedef enum { JOB_EXPAND, JOB_COMPRESS } JobKind;

typedef struct Job Job;
struct Job {
	JobKind kind;
	char **paths;               /* expand: the archive; compress: the items */
	char *dir;                  /* the folder the result goes in */
	char *name;                 /* what is being worked on, to show: "foo.zip", "Photos" */
	char *dir_name;             /* the folder's name, to show: "Downloads" */
	GIcon *icon;
	GCancellable *cancel;

	/* Progress, written by the job's thread and read by the window (under lock). */
	GMutex lock;
	guint64 done, total;        /* bytes; total 0: not known (the bar pulses) */
	char *note;                 /* instead of the sizes, when there are none */
	gint64 started;             /* g_get_monotonic_time() */

	/* The outcome. */
	char *result;               /* the file or folder made */
	char *error;                /* why it failed (NULL: it didn't, or it was stopped) */
	char *warning;              /* it worked, but not for everything */
	gboolean stopped;

	/* A password, asked for from the job's thread (see window.c). */
	GCond pw_cond;
	gboolean pw_waiting;
	char *pw;                   /* the last one tried (libarchive keeps a pointer) */
	char *pw_answer;            /* handed over from the dialog; NULL: none given */
	GtkWidget *pw_dialog;
	int pw_tries;

	/* The window's row for it. */
	GtkWidget *row, *bar, *title, *detail, *stop;
	guint show_id;
	gboolean finished;
};

/* ---- jobs.c ---- */
Job *job_new(JobKind kind, char **paths);
void job_free(Job *j);
void job_run(Job *j, GAsyncReadyCallback done, gpointer data);
/* The name a .zip of PATHS gets, and the folder it goes in (newly allocated). */
char *compress_name_for(char **paths);
/* Is unar (The Unarchiver) installed? It reads StuffIt X. */
gboolean have_unar(void);
/* "foo.tar.gz" -> "foo"; "notes.txt.gz" -> "notes.txt". */
char *strip_archive_ext(const char *name);

/* ---- window.c ---- */
void arc_startup(void);
void arc_add_job(Job *j);
/* From a job's thread: ask for the archive's password and wait for the answer.
 * NULL: none (the person chose Stop). */
char *arc_ask_password(Job *j);
void arc_error(const char *primary, const char *secondary);
void arc_open_dialog(void);
void arc_compress_dialog(void);
void arc_stop_all(void);
