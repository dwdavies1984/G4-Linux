/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The classic Mac's archives and disk images, for Archive Utility, in plain C:
 *
 *   StuffIt 1.5 to 4 (.sit, "SIT!") and StuffIt 5 (and the .sea apps they come in),
 *   Compact Pro (.cpt), BinHex 4 (.hqx), MacBinary I, II and III (.bin),
 *   AppleSingle, and disk images holding an HFS volume: DiskCopy 4.2 (.img,
 *   .image, .dsk), raw HFS images (.dsk, .hfv, .img), and CD images with an Apple
 *   partition map or an ISO/HFS hybrid (.toast, .cdr, .iso).
 *
 * A file's data fork is written under its name. Its resource fork and Finder
 * details (type, creator, flags) go beside it in an AppleDouble file, "._NAME", as
 * macOS writes them on disks that have no room for them: Files hides them, a Mac
 * reads them back, and the Classic Mac emulators can use them. A wrapper around an
 * archive (a .sit inside a .hqx, a .sea inside a .bin) is opened in one go.
 *
 * Not read: StuffIt X (.sitx), StuffIt's old methods 5, 8 and 14, password-
 * protected items, MFS floppies, and Disk Copy 6's compressed images. HFS+ images
 * are 7-Zip's (Archive Utility tries it). */
#pragma once

#include <glib.h>

typedef struct {
	gboolean (*stopped)(gpointer data);
	void (*note)(gpointer data, const char *name);          /* what it is on now */
	void (*progress)(gpointer data, guint64 done, guint64 total);
	gpointer data;
} MacArcHooks;

typedef enum {
	MACARC_OK,              /* expanded (perhaps with *WARNING) */
	MACARC_NOT_MINE,        /* not a format read here */
	MACARC_FAILED,          /* *REASON says why */
	MACARC_STOPPED,
} MacArcResult;

/* Is PATH, by what it holds, something macarc_expand reads? */
gboolean macarc_recognise(const char *path);

/* Is PATH a StuffIt X archive (which only The Unarchiver reads)? */
gboolean macarc_is_stuffit_x(const char *path);

/* Expand PATH into DEST, an empty folder. On MACARC_FAILED, *REASON is why; on
 * MACARC_OK, *WARNING may say what couldn't be read (the rest is there). */
MacArcResult macarc_expand(const char *path, const char *dest, const MacArcHooks *hooks, char **reason,
			   char **warning);
