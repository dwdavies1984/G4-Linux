/* Software Update: which G4 Linux this is (as the G4 menu's About window says it: fetch-info, else
 * /etc/os-release), and the menu bar's own Software Update window (g4-shell --open
 * update), which finds, checks and installs G4 Linux's signed releases. */
#define _GNU_SOURCE
#include "settings.h"

#include <string.h>

static GtkWidget *version_label, *update_button, *live_note;

static char *os_release(const char *key)
{
	g_autofree char *f = sys_path("/etc/os-release"), *text = NULL;
	if (!g_file_get_contents(f, &text, NULL, NULL))
		return NULL;
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	g_autofree char *want = g_strconcat(key, "=", NULL);
	for (char **l = lines; *l; l++)
		if (g_str_has_prefix(*l, want)) {
			char *v = g_strstrip(g_strdup(*l + strlen(want)));
			/* Unquoted, as the shell would read it. */
			char *u = g_shell_unquote(v, NULL);
			g_free(v);
			return u;
		}
	return NULL;
}

static void on_fetch_info(GObject *o, GAsyncResult *res, gpointer u)
{
	(void)u;
	g_autofree char *out = NULL;
	if (g_subprocess_communicate_utf8_finish(G_SUBPROCESS(o), res, &out, NULL, NULL) &&
	    g_subprocess_get_successful(G_SUBPROCESS(o)) && out && *g_strstrip(out) && version_label)
		gtk_label_set_text(GTK_LABEL(version_label), out);
}

void update_shown(void)
{
	g_autofree char *pretty = os_release("PRETTY_NAME");
	gtk_label_set_text(GTK_LABEL(version_label), pretty ? pretty : "G4 Linux");
	/* "G4 Linux 2026.12.5, update 2": the release and the update last installed. */
	g_autofree char *fetch = sys_path("/usr/libexec/g4linux/fetch-info");
	if (g_file_test(fetch, G_FILE_TEST_IS_EXECUTABLE)) {
		GSubprocess *p = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL,
						  fetch, "system", NULL);
		if (p) {
			g_subprocess_communicate_utf8_async(p, NULL, NULL, on_fetch_info, NULL);
			g_object_unref(p);
		}
	}
	gtk_widget_set_sensitive(update_button, !live_cd());
	gtk_widget_set_visible(live_note, live_cd());
}

/* "PowerBook", "iBook", "Power Mac": what the G4 menu's "About This ..." calls this Mac
 * (Open Firmware's model, looked up in G4 Linux's models.txt, as g4-shell does). */
static char *machine_kind(void)
{
	g_autofree char *mf = sys_path("/proc/device-tree/model"), *model = NULL;
	g_autofree char *tf = sys_path(DATA "/models.txt"), *table = NULL;
	if (g_file_get_contents(mf, &model, NULL, NULL) && g_file_get_contents(tf, &table, NULL, NULL)) {
		g_strstrip(model);
		g_auto(GStrv) lines = g_strsplit(table, "\n", -1);
		for (char **l = lines; *l; l++) {
			g_auto(GStrv) f = g_strsplit(*l, "|", 4);
			if (g_strv_length(f) == 4 && !strcmp(f[0], model) && g_str_has_suffix(f[2], " G4"))
				return g_strndup(f[2], strlen(f[2]) - 3);
		}
	}
	return g_strdup("Computer");
}

static void on_update(GtkButton *b, gpointer u) { (void)b; (void)u; shell_open("update"); }
static void on_about(GtkButton *b, gpointer u) { (void)b; (void)u; shell_open("about"); }

GtkWidget *update_build(void)
{
	GtkWidget *page = page_new();
	GtkWidget *g = group_new(page, NULL);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
	GtkWidget *icon = gtk_image_new_from_icon_name("g4-update", GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(icon), 56);
	gtk_box_pack_start(GTK_BOX(row), icon, FALSE, FALSE, 0);
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
	gtk_widget_set_valign(col, GTK_ALIGN_CENTER);
	version_label = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(version_label), 0);
	gtk_label_set_selectable(GTK_LABEL(version_label), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(version_label), "g4s-big");
	gtk_box_pack_start(GTK_BOX(col), version_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(col), note_new("G4 Linux looks for updates by itself, two minutes after you log in and "
						  "every six hours, and tells you in the G4 menu when one is ready."),
			   FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), col, TRUE, TRUE, 0);
	group_add(g, row);
	update_button = gtk_button_new_with_label("Software Update…");
	gtk_style_context_add_class(gtk_widget_get_style_context(update_button), "suggested-action");
	g_signal_connect(update_button, "clicked", G_CALLBACK(on_update), NULL);
	g_autofree char *kind = machine_kind(), *about_label = g_strdup_printf("About This %s…", kind);
	GtkWidget *about = gtk_button_new_with_label(about_label);
	g_signal_connect(about, "clicked", G_CALLBACK(on_about), NULL);
	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_box_pack_end(GTK_BOX(buttons), update_button, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(buttons), about, FALSE, FALSE, 0);
	group_add(g, buttons);
	live_note = row_note(page, "G4 Linux is running from the disc: install it to get updates.");
	gtk_widget_set_no_show_all(live_note, TRUE);
	update_shown();
	return page;
}
