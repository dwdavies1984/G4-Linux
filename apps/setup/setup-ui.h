/* SPDX-License-Identifier: GPL-2.0-or-later */
/* setup-ui.h: the look shared by Install G4 Linux (g4-installer) and the Setup Assistant
 * (g4-setup-assistant): G4 Linux's GTK theme and Inter, the words' sizes, the frosted
 * wallpaper, this Mac's name and picture, and a few small things both need. */
#pragma once

#include <gtk/gtk.h>

#ifndef DATA
#define DATA "/usr/share/g4linux"
#endif

/* The theme and our CSS. no_desktop: nothing serves XSETTINGS (the assistant before the
 * login window, as root): G4's theme, icons, Inter and the pointer are set here. */
void sui_init(gboolean no_desktop);

void sui_class(GtkWidget *w, const char *cls);
/* A label: cls (or NULL), xalign 0, .5 or 1, wrapped to at most chars (0: no wrap). */
GtkWidget *sui_label(const char *text, const char *cls, float xalign, int chars);
GtkWidget *sui_markup(const char *markup, const char *cls, float xalign, int chars);
GtkWidget *sui_button(const char *label, const char *cls, GCallback clicked, gpointer data);
/* A part that comes and goes: all of it shown, then it alone hidden, and left out of show_all. */
void sui_hideable(GtkWidget *w);

/* A file of G4 Linux's: DATA/rel, or $G4_SETUP_DATA/rel when that is set (the tests). */
char *sui_data(const char *rel);
/* A system file (/etc/os-release...): with $G4_SETUP_ROOT before it when that is set. */
char *sui_sys(const char *path);

/* This Mac, from Open Firmware's model and models.txt: its name ("iMac G4"), detail
 * ("17-inch, 2002"), what to call it in a sentence (kind: PowerBook, iBook, iMac, eMac,
 * Power Mac, Cube, Mac mini, Xserve; "Mac" for one models.txt doesn't know), and its
 * picture's name in DATA/icons/models. */
typedef struct {
	char *model;      /* Open Firmware's: PowerBook6,2 */
	char *name;       /* PowerBook G4 12-inch */
	char *detail;     /* Late 2003 ... */
	char *kind;       /* PowerBook, iMac, Power Mac, Cube... */
	char *icon;
} Machine;
const Machine *sui_machine(void);
GdkPixbuf *sui_machine_picture(int size);
gboolean sui_machine_is_laptop(void);       /* a PowerBook or an iBook: a trackpad, a battery */

/* The wallpaper at w x h (filled, centred), frosted and dimmed, as the login window
 * shows it. file NULL: the default (Aoraki at sunset). */
cairo_surface_t *sui_frosted(const char *file, int w, int h, double dim);
cairo_surface_t *sui_wallpaper(const char *file, int w, int h);
char *sui_default_wallpaper(void);

/* A rounded rectangle's path. */
void sui_rounded(cairo_t *cr, double x, double y, double w, double h, double r);

/* "60 GB", "750 MB": sizes as the Finder writes them (1000s). */
char *sui_size(guint64 bytes);
/* "About 8 minutes remaining", "Less than a minute remaining" */
char *sui_remaining(double seconds);

/* The G4 Linux mark (the rainbow G4), drawn into a size x size square. */
GdkPixbuf *sui_logo(int size);
/* An icon of the theme's, or a picture file of ours, at size. */
GtkWidget *sui_icon(const char *name, int size);
/* A disk, drawn here (no maker's mark): the Mac's own drive, or a USB stick. */
GtkWidget *sui_drive(int size, gboolean usb);
