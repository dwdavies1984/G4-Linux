/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-contacts: G4 Linux's Contacts.
 *
 *   g4-contacts [FILE.vcf...]       the window (a file given is offered for import)
 *   g4-contacts --show UID          the window, at a card (Calendar's birthdays)
 *   g4-contacts --emails [WORDS]    "Name <address>" for everyone matching, for Mail
 *   g4-contacts --import FILE       add the cards in a .vcf file to the first address book
 *   g4-contacts --sync              sync every account's address books now
 *
 * The first window stays running; a later g4-contacts hands it its files over D-Bus. */
#include "contacts.h"

#include <locale.h>
#include <stdio.h>
#include <string.h>

static char *opt_show;
static gboolean opt_emails, opt_sync, opt_version;
static char **opt_import;
static char **rest;

static int list_emails(void)
{
	prefs_load();
	store_init();
	store_load();
	g_autofree char *words = rest[1] ? g_strjoinv(" ", rest + 1) : NULL;
	g_autoptr(GPtrArray) people = store_people(NULL, NULL, words);
	for (guint i = 0; i < people->len; i++) {
		Contact *c = people->pdata[i];
		for (guint k = 0; k < c->fields[F_EMAIL]->len; k++) {
			Field *f = c->fields[F_EMAIL]->pdata[k];
			/* A name with commas or quotes in it is quoted, as mail headers want. */
			gboolean quote = strpbrk(c->display, ",;:\"()<>@[]") != NULL;
			if (quote) {
				g_autofree char *esc = g_strescape(c->display, NULL);
				printf("\"%s\" <%s>\n", esc, f->value);
			} else {
				printf("%s <%s>\n", c->display, f->value);
			}
		}
	}
	return 0;
}

static int import_files(void)
{
	prefs_load();
	store_init();
	store_load();
	Book *b = store_default_book();
	int total = 0;
	for (int i = 0; opt_import[i]; i++) {
		GError *err = NULL;
		int n = import_vcf(opt_import[i], b, &err);
		if (n < 0) {
			g_printerr("g4-contacts: %s: %s\n", opt_import[i], err->message);
			g_error_free(err);
			return 1;
		}
		printf("%s: %d cards into “%s”\n", opt_import[i], n, b->name);
		total += n;
	}
	return total ? 0 : 1;
}

static int sync_all(void)
{
	SyncTarget t = {.kind = DAV_CARDDAV, .root = vdir_root(DAV_CARDDAV)};
	SyncResult *r = sync_now(&t, NULL, FALSE);
	printf("fetched %d, sent %d, deleted %d, %u address books changed, %u removed\n", r->fetched, r->sent, r->deleted,
	       r->changed->len, r->removed->len);
	int status = 0;
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, r->errors);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		g_printerr("g4-contacts: %s\n", (char *)v);
		status = 1;
	}
	sync_result_free(r);
	g_free(t.root);
	return status;
}

static char *pending_show;

static gboolean show_pending(gpointer u)
{
	(void)u;
	Contact *c = pending_show ? contact_find(pending_show) : NULL;
	if (c)
		window_show(c);
	g_clear_pointer(&pending_show, g_free);
	return G_SOURCE_REMOVE;
}

static void act_show(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)a; (void)u;
	g_free(pending_show);
	pending_show = g_strdup(g_variant_get_string(p, NULL));
	window_new();
	gtk_window_present(GTK_WINDOW(main_window));
	g_idle_add(show_pending, NULL);
}

static void on_startup(GApplication *a, gpointer u)
{
	(void)u;
	prefs_load();
	store_init();
	store_load();
	gdk_set_program_class("Contacts");
	gtk_window_set_default_icon_name("g4-contacts");
	static const GActionEntry acts[] = {{.name = "show-card", .activate = act_show, .parameter_type = "s"}};
	g_action_map_add_action_entries(G_ACTION_MAP(a), acts, G_N_ELEMENTS(acts), NULL);
}

static void on_activate(GApplication *a, gpointer u)
{
	(void)a; (void)u;
	window_new();
}

static void on_open(GApplication *a, GFile **files, gint n, const char *hint, gpointer u)
{
	(void)a; (void)hint; (void)u;
	window_new();
	for (int i = 0; i < n; i++)
		window_open_vcf(files[i]);
}

static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int main(int argc, char **argv)
{
	setlocale(LC_ALL, "");
	g_set_prgname("g4-contacts");
	g_set_application_name("Contacts");
	static const GOptionEntry entries[] = {
		{"show", 0, 0, G_OPTION_ARG_STRING, &opt_show, "Show a card", "UID"},
		{"emails", 0, 0, G_OPTION_ARG_NONE, &opt_emails, "List \"Name <address>\" for everyone matching the words that follow", NULL},
		{"import", 0, 0, G_OPTION_ARG_FILENAME_ARRAY, &opt_import, "Add the cards in a .vcf file", "FILE"},
		{"sync", 0, 0, G_OPTION_ARG_NONE, &opt_sync, "Sync every account's address books now", NULL},
		{"version", 'v', 0, G_OPTION_ARG_NONE, &opt_version, "Show Contacts' version", NULL},
		{NULL, 0, 0, 0, NULL, NULL, NULL},
	};
	GOptionContext *ctx = g_option_context_new("[FILE.vcf…]");
	g_option_context_set_summary(ctx, "Contacts: G4 Linux's address book.");
	g_option_context_add_main_entries(ctx, entries, NULL);
	g_option_context_set_ignore_unknown_options(ctx, TRUE);
	GError *err = NULL;
	if (!g_option_context_parse(ctx, &argc, &argv, &err)) {
		g_printerr("g4-contacts: %s\n", err->message);
		return 2;
	}
	g_option_context_free(ctx);
	rest = argv;
	if (opt_version) {
		printf("Contacts %s (g4-contacts), for G4 Linux\n", CONTACTS_VERSION);
		return 0;
	}
	if (opt_emails)
		return list_emails();
	if (opt_import)
		return import_files();
	if (opt_sync)
		return sync_all();
	gboolean unique = have_session_bus() && !g_getenv("G4_CONTACTS_NO_UNIQUE");
	app = gtk_application_new(CONTACTS_APP_ID, G_APPLICATION_HANDLES_OPEN |
				  (unique ? G_APPLICATION_DEFAULT_FLAGS : G_APPLICATION_NON_UNIQUE));
	g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
	if (opt_show) {
		if (!g_application_register(G_APPLICATION(app), NULL, NULL))
			return 1;
		g_action_group_activate_action(G_ACTION_GROUP(app), "show-card", g_variant_new_string(opt_show));
		if (g_application_get_is_remote(G_APPLICATION(app)))
			return 0;
	}
	int status = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return status;
}
