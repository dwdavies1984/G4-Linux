/* Disk Utility: G4 Linux's disk tool, after Mac OS X 10.15 Catalina's.
 *
 *   g4-diskutil                  the window (one runs at a time; a second start shows it)
 *
 * For tests and screenshots:
 *   --select DEVICE              choose /dev/sdb1 (or DEVICE#fs: a disk's own file system)
 *   --sheet NAME                 then open a task's sheet: erase, partition, firstaid, burn,
 *                                restore, info, newimage, newimage-folder, openimage
 *   --size WxH                   the window's size
 *   --write-icon FILE [SIZE]     write the program's icon as a PNG (128 pixels) and stop
 *
 * Everything that changes a disk asks first, in a sheet, and goes through udisks or the
 * helper, so polkit asks for the password. The disk G4 Linux is running from is never
 * changed (model.c locks it; the helper refuses it too). */
#include "diskutil.h"
#include <stdlib.h>
#include <string.h>

static const char *CSS =
	"window.g4-diskutil { background-color: #ececec; }"
	".g4-diskutil label, .g4-diskutil button, .g4-diskutil entry, .g4-diskutil treeview, .g4-diskutil combobox {"
	"  font-family: Inter; font-size: 13px; }"
	".g4-diskutil label { color: #1d1d1f; }"
	".g4-diskutil label:disabled { color: #a5a5aa; }"
	/* The toolbar: grey, a little lighter at the top, each tool a button with its name below */
	".du-toolbar { background-image: linear-gradient(to bottom, #efefef, #dcdcdc); border-bottom: 1px solid #b9b9bd;"
	"  padding: 6px 14px 5px; }"
	".du-toolbar button { min-height: 24px; min-width: 34px; padding: 1px 8px; border-radius: 6px; border: 1px solid #c6c6ca;"
	"  border-bottom-color: #b4b4b8; background-image: linear-gradient(to bottom, #ffffff, #f4f4f5); box-shadow: none;"
	"  color: #4d4d52; outline: none; }"
	".du-toolbar button:hover { background-image: linear-gradient(to bottom, #ffffff, #ececee); }"
	".du-toolbar button:active { background-image: linear-gradient(to bottom, #dcdce0, #e6e6ea); }"
	".du-toolbar button:disabled { color: #bdbdc2; background-image: linear-gradient(to bottom, #f7f7f7, #f1f1f2); border-color: #d6d6d9; }"
	".du-toolbar .linked button { border-radius: 0; }"
	".du-toolbar .linked button:first-child { border-radius: 6px 0 0 6px; border-right-width: 0; }"
	".du-toolbar .linked button:last-child { border-radius: 0 6px 6px 0; }"
	".g4-diskutil label.du-tool-label { font-size: 12px; color: #3a3a3c; margin: 0 4px; }"
	".g4-diskutil label.du-tool-label:disabled { color: #a9a9ae; }"
	/* The sidebar */
	".du-sidebar, .du-sidebar treeview.view, .du-sidebar viewport { background-color: #e4e4e6; }"
	".du-sidebar { border-right: 1px solid #c9c9cd; }"
	".du-sidebar treeview.view { padding: 4px 0; color: #1d1d1f; -GtkTreeView-vertical-separator: 2; }"
	".du-sidebar treeview.view:selected, .du-sidebar treeview.view:selected:focus { background-color: #0a78f0; color: #ffffff; }"
	".du-sidebar treeview.view:selected:backdrop { background-color: #c9c9ce; color: #1d1d1f; }"
	".du-sidebar treeview.view.expander { color: #86868b; }"
	".du-sidebar treeview.view.expander:selected { color: #ffffff; }"
	/* The details */
	".du-pane, .du-pane viewport { background-color: #ececec; }"
	".du-details { padding: 26px 34px 30px; }"
	".g4-diskutil label.du-empty { color: #86868b; font-size: 14px; }"
	".g4-diskutil label.du-title { font-size: 24px; font-weight: 700; }"
	".g4-diskutil label.du-sub { color: #6e6e73; font-size: 14px; }"
	".g4-diskutil label.du-sub2 { color: #86868b; font-size: 12px; }"
	".du-capbox { border: 1px solid #a9a9ae; border-radius: 5px; background-color: transparent; }"
	".g4-diskutil label.du-cap { font-size: 21px; font-weight: 300; color: #48484c; padding: 4px 18px; }"
	".g4-diskutil label.du-capcap { font-size: 10px; color: #6e6e73; letter-spacing: 1px; }"
	".du-sep { background-color: #d2d2d5; min-height: 1px; margin-top: 22px; }"
	".du-notice { background-color: #fdf3d4; border: 1px solid #ecd48d; border-radius: 6px; padding: 8px 12px; margin-top: 16px; color: #6b5200; }"
	".g4-diskutil .du-notice label { font-size: 12px; color: #5c4600; }"
	".du-info { background-color: #f7f7f7; border: 1px solid #c8c8cc; border-radius: 5px; padding: 2px 0; }"
	".g4-diskutil label.du-key, .du-val { padding: 8px 14px; }"
	".du-cell { border-bottom: 1px solid #dddde0; }"
	".du-vsep { background-color: #d2d2d5; min-width: 1px; margin: 8px 0; }"
	".g4-diskutil label.du-error, .du-val.du-error { color: #d70015; }"
	/* Sheets: drop from under the toolbar, with a shadow; the window behind waits */
	".du-scrim { background-color: rgba(0,0,0,0.05); }"
	".du-sheet { background-color: #ececec; border: 1px solid #a9a9ad; border-top-width: 0; border-radius: 0 0 9px 9px;"
	"  box-shadow: 0 12px 30px rgba(0,0,0,0.38), 0 0 0 1px rgba(0,0,0,0.04); padding: 20px 22px 16px; margin: 0 26px 34px; }"
	".g4-diskutil label.du-sheet-title { font-weight: 700; }"
	".g4-diskutil label.du-sheet-text { font-size: 12px; }"
	".g4-diskutil label.du-sheet-note { font-size: 11px; color: #6e6e73; }"
	".g4-diskutil label.du-sheet-note.du-error { color: #d70015; }"
	".du-log, .du-log textview, .du-log textview text { background-color: #ffffff; }"
	".du-log { border: 1px solid #c6c6ca; }"
	".du-log textview { font-family: monospace; font-size: 11px; color: #2c2c2e; }"
	".g4-diskutil label.du-howto { background-color: #ffffff; border: 1px solid #d0d0d4; border-radius: 6px; padding: 10px 12px; font-size: 12px; }"
	".du-info-list { min-width: 420px; }"
	".g4-diskutil .du-info-list label.du-key, .g4-diskutil .du-info-list label.du-info-val { padding: 0; }"
	".g4-diskutil .du-info-list label.du-key { color: #6e6e73; }"
	".g4-diskutil expander title label { font-size: 12px; }";

static int width = 900, height = 580;
static char *select_dev, *open_sheet;

static gboolean do_open_sheet(gpointer u)
{
	(void)u;
	window_open_sheet(open_sheet);
	return G_SOURCE_REMOVE;
}

static void activate(GtkApplication *a, gpointer u)
{
	(void)a;
	(void)u;
	if (main_window()) {
		gtk_window_present(main_window());
		return;
	}
	gdk_set_program_class("Disk Utility");   /* WM_CLASS ("g4-diskutil", "Disk Utility"): the menu bar's name */
	GtkCssProvider *p = gtk_css_provider_new();
	gtk_css_provider_load_from_data(p, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(p);
	window_new(width, height);
	if (select_dev)
		window_select(select_dev);
	if (open_sheet)
		g_timeout_add(500, do_open_sheet, NULL);
}

static int write_icon(const char *file, int size)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
	cairo_t *cr = cairo_create(s);
	draw_app_icon(cr, size);
	cairo_destroy(cr);
	cairo_status_t st = cairo_surface_write_to_png(s, file);
	cairo_surface_destroy(s);
	if (st != CAIRO_STATUS_SUCCESS) {
		g_printerr("g4-diskutil: can't write %s: %s\n", file, cairo_status_to_string(st));
		return 1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	int n = 1;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--select") && i + 1 < argc)
			select_dev = argv[++i];
		else if (!strcmp(argv[i], "--sheet") && i + 1 < argc)
			open_sheet = argv[++i];
		else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
			if (sscanf(argv[++i], "%dx%d", &width, &height) != 2 || width < 400 || height < 300) {
				g_printerr("g4-diskutil: --size wants WIDTHxHEIGHT\n");
				return 2;
			}
		} else if (!strcmp(argv[i], "--write-icon") && i + 1 < argc) {
			int size = i + 2 < argc ? atoi(argv[i + 2]) : 128;
			return write_icon(argv[i + 1], size > 0 ? size : 128);
		} else if (!strcmp(argv[i], "--help")) {
			g_print("usage: g4-diskutil [--select DEVICE] [--sheet NAME] [--size WxH] | --write-icon FILE [SIZE]\n");
			return 0;
		} else
			argv[n++] = argv[i];
	}
	argc = n;
	g_set_application_name("Disk Utility");
	g_set_prgname("g4-diskutil");
	gdk_set_program_class("Disk Utility");
	GApplicationFlags flags = g_getenv("G4_DISKUTIL_NO_UNIQUE") ? G_APPLICATION_NON_UNIQUE : (GApplicationFlags)0;
	GtkApplication *app = gtk_application_new("org.g4linux.DiskUtility", flags);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
