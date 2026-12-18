/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-calendar: G4 Linux's Calendar.
 *
 *   g4-calendar [FILE.ics...]        the window (a file given is offered for import)
 *   g4-calendar --show UID [--at T]  the window, at an event (from an alert)
 *   g4-calendar --daemon             the helper started with the session: alerts, sync
 *   g4-calendar --sync               sync every account now, and say what happened
 *   g4-calendar --list FROM [TO]     the events from FROM to TO (YYYY-MM-DD), one a line
 *   g4-calendar --import FILE [--calendar NAME]
 *   g4-calendar --add-account URL USER [NAME]   (the password on standard input)
 *
 * The first window stays running; a later g4-calendar hands it its files over D-Bus. */
#include "cal.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *opt_show, *opt_calendar, *opt_view, *opt_date;
static gint64 opt_at;
static gboolean opt_daemon, opt_sync, opt_version, opt_all, opt_self_test, opt_tsv;
static char *opt_list, *opt_account;
static char **opt_import;
static char **rest;                     /* the words after the options */

static void start(void)
{
	settings_load();
	time_init();
	store_init();
}

static int list_events(void)
{
	start();
	store_load_now();
	int y, m, d;
	if (!parse_date(opt_list, &y, &m, &d)) {
		g_printerr("g4-calendar: --list FROM [TO], as YYYY-MM-DD\n");
		return 2;
	}
	gint64 from = day_start(y, m, d), to = add_days(from, 1);
	if (rest[1] && parse_date(rest[1], &y, &m, &d))
		to = add_days(day_start(y, m, d), 1);
	g_autoptr(GArray) occ = store_range(from, to, opt_all);
	for (guint i = 0; i < occ->len; i++) {
		Occ *o = &g_array_index(occ, Occ, i);
		if (opt_tsv) {
			/* (tabs and line ends in titles made spaces) */
			g_autofree char *t = g_strdup(o->summary ? o->summary : ""), *l = g_strdup(o->location ? o->location : "");
			g_strdelimit(t, "\t\r\n", ' ');
			g_strdelimit(l, "\t\r\n", ' ');
			printf("%" G_GINT64_FORMAT "\t%" G_GINT64_FORMAT "\t%d\t%s\t%s\t%s\t%06x\n", o->start, o->end, o->allday, t, l,
			       o->ev->cal->name, o->ev->cal->color & 0xffffff);
			continue;
		}
		g_autoptr(GDateTime) s = local_dt(o->start);
		g_autoptr(GDateTime) e = local_dt(o->end);
		g_autofree char *a = g_date_time_format(s, o->allday ? "%Y-%m-%d" : "%Y-%m-%d %H:%M %Z");
		g_autofree char *b = g_date_time_format(e, o->allday ? "%Y-%m-%d" : "%H:%M");
		printf("%s%s%s\t%s\t%s\n", a, o->allday ? " (all day) to " : " to ", b,
		       o->summary ? o->summary : "", o->ev->cal->name);
	}
	return 0;
}

static int import_file(void)
{
	start();
	store_load_now();
	Calendar *c = NULL;
	for (guint i = 0; opt_calendar && i < calendars->len; i++)
		if (!strcmp(((Calendar *)calendars->pdata[i])->name, opt_calendar))
			c = calendars->pdata[i];
	if (!c)
		c = store_default_calendar();
	int total = 0;
	for (int i = 0; opt_import[i]; i++) {
		GError *err = NULL;
		gint64 t0 = g_get_monotonic_time();
		int n = import_ics(opt_import[i], c, &err);
		if (n < 0) {
			g_printerr("g4-calendar: %s: %s\n", opt_import[i], err->message);
			g_error_free(err);
			return 1;
		}
		printf("%s: %d events into “%s” (%.2f s)\n", opt_import[i], n, c->name,
		       (g_get_monotonic_time() - t0) / 1e6);
		total += n;
	}
	store_flush();
	return total ? 0 : 1;
}

static int add_account(void)
{
	if (!rest[1]) {
		g_printerr("g4-calendar: --add-account URL USER [NAME], with the password on standard input\n");
		return 2;
	}
	char pass[1024];
	if (!fgets(pass, sizeof pass, stdin)) {
		g_printerr("g4-calendar: no password on standard input\n");
		return 2;
	}
	pass[strcspn(pass, "\r\n")] = 0;
	Account *a = account_new(PROV_OTHER);
	g_free(a->caldav);
	g_free(a->carddav);
	g_free(a->user);
	g_free(a->name);
	a->caldav = g_strdup(opt_account);
	a->carddav = g_strdup(opt_account);
	a->user = g_strdup(rest[1]);
	a->name = g_strdup(rest[2] ? rest[2] : "Account");
	g_autoptr(GPtrArray) list = accounts_load();
	GError *err = NULL;
	if (!password_set(a->id, pass, &err)) {
		g_printerr("g4-calendar: %s\n", err->message);
		return 1;
	}
	memset(pass, 0, sizeof pass);
	printf("%s\n", a->id);
	g_ptr_array_add(list, a);
	return accounts_save(list, &err) ? 0 : 1;
}

static int sync_all(void)
{
	settings_load();
	time_init();
	SyncTarget t = {.kind = DAV_CALDAV, .component = "VEVENT", .root = vdir_root(DAV_CALDAV)};
	gint64 t0 = g_get_monotonic_time();
	SyncResult *r = sync_now(&t, NULL, FALSE);      /* as in the background: a ctag unchanged is enough */
	printf("fetched %d, sent %d, deleted %d, %u calendars changed, %u removed (%.2f s)\n", r->fetched, r->sent,
	       r->deleted, r->changed->len, r->removed->len, (g_get_monotonic_time() - t0) / 1e6);
	GHashTableIter it;
	gpointer k, v;
	int status = 0;
	g_hash_table_iter_init(&it, r->errors);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		g_printerr("g4-calendar: %s\n", (char *)v);
		status = 1;
	}
	sync_result_free(r);
	g_free(t.root);
	return status;
}

/* ---- The window ---- */

static gint64 pending_at;
static char *pending_show;

static gboolean show_pending(gpointer u)
{
	(void)u;
	if (!store_loaded)
		return G_SOURCE_CONTINUE;
	if (pending_show)
		window_show_event(pending_show, pending_at);
	g_clear_pointer(&pending_show, g_free);
	return G_SOURCE_REMOVE;
}

static void act_show(GSimpleAction *a, GVariant *p, gpointer u)
{
	(void)a; (void)u;
	const char *s = g_variant_get_string(p, NULL);
	const char *tab = strchr(s, '\t');
	g_free(pending_show);
	pending_show = tab ? g_strndup(s, tab - s) : g_strdup(s);
	pending_at = tab ? g_ascii_strtoll(tab + 1, NULL, 10) : 0;
	window_new();
	gtk_window_present(GTK_WINDOW(main_window));
	g_timeout_add(200, show_pending, NULL);
}

static void on_startup(GApplication *app, gpointer u)
{
	(void)u;
	start();
	gdk_set_program_class("Calendar");
	gtk_window_set_default_icon_name("g4-calendar");
	static const GActionEntry acts[] = {{.name = "show-event", .activate = act_show, .parameter_type = "s"}};
	g_action_map_add_action_entries(G_ACTION_MAP(app), acts, G_N_ELEMENTS(acts), NULL);
	if (opt_view) {
		static const char *const v[] = {"day", "week", "month", "year"};
		for (int i = 0; i < VIEW_COUNT; i++)
			if (!g_ascii_strcasecmp(opt_view, v[i]))
				settings.view = i;
	}
	int y, m, d;
	if (opt_date && parse_date(opt_date, &y, &m, &d))
		view_date = day_start(y, m, d);
}

static void on_activate(GApplication *app, gpointer u)
{
	(void)app; (void)u;
	window_new();
}

static void on_open(GApplication *app, GFile **files, gint n, const char *hint, gpointer u)
{
	(void)app; (void)hint; (void)u;
	window_new();
	for (int i = 0; i < n; i++)
		window_open_ics(files[i]);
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
	g_set_prgname("g4-calendar");
	g_set_application_name("Calendar");
	static const GOptionEntry early[] = {
		{"daemon", 0, 0, G_OPTION_ARG_NONE, &opt_daemon, "Run the helper: alerts and background sync", NULL},
		{"sync", 0, 0, G_OPTION_ARG_NONE, &opt_sync, "Sync every account now", NULL},
		{"list", 0, 0, G_OPTION_ARG_STRING, &opt_list, "List the events from a day (to another: --list FROM TO)", "YYYY-MM-DD"},
		{"all", 0, 0, G_OPTION_ARG_NONE, &opt_all, "With --list: hidden calendars too", NULL},
		{"tsv", 0, 0, G_OPTION_ARG_NONE, &opt_tsv, "With --list: for programs (start, end, all-day, title, place, calendar, colour; tab-separated)", NULL},
		{"import", 0, 0, G_OPTION_ARG_FILENAME_ARRAY, &opt_import, "Import an .ics file", "FILE"},
		{"calendar", 0, 0, G_OPTION_ARG_STRING, &opt_calendar, "With --import: the calendar to add to", "NAME"},
		{"add-account", 0, 0, G_OPTION_ARG_STRING, &opt_account, "Add a CalDAV/CardDAV account: --add-account URL USER [NAME], the password on standard input", "URL"},
		{"show", 0, 0, G_OPTION_ARG_STRING, &opt_show, "Show an event", "UID"},
		{"at", 0, 0, G_OPTION_ARG_INT64, &opt_at, "With --show: which occurrence (seconds since 1970)", "T"},
		{"view", 0, 0, G_OPTION_ARG_STRING, &opt_view, "Start in a view: day, week, month or year", "VIEW"},
		{"date", 0, 0, G_OPTION_ARG_STRING, &opt_date, "Start at a date", "YYYY-MM-DD"},
		{"version", 'v', 0, G_OPTION_ARG_NONE, &opt_version, "Show Calendar's version", NULL},
		{"self-test", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_NONE, &opt_self_test, "Test changing repeating events", NULL},
		{NULL, 0, 0, 0, NULL, NULL, NULL},
	};
	GOptionContext *ctx = g_option_context_new("[FILE.ics…]");
	g_option_context_set_summary(ctx, "Calendar: G4 Linux's calendar.");
	g_option_context_add_main_entries(ctx, early, NULL);
	g_option_context_set_ignore_unknown_options(ctx, TRUE);
	g_option_context_set_help_enabled(ctx, TRUE);
	GError *err = NULL;
	if (!g_option_context_parse(ctx, &argc, &argv, &err)) {
		g_printerr("g4-calendar: %s\n", err->message);
		return 2;
	}
	g_option_context_free(ctx);
	rest = argv;
	if (opt_version) {
		printf("Calendar %s (g4-calendar), for G4 Linux\n", CAL_VERSION);
		return 0;
	}
	if (opt_daemon) {
		start();
		return daemon_main();
	}
	if (opt_sync)
		return sync_all();
	if (opt_self_test) {
		start();
		return self_test();
	}
	if (opt_list)
		return list_events();
	if (opt_import)
		return import_file();
	if (opt_account)
		return add_account();

	gboolean unique = have_session_bus() && !g_getenv("G4_CALENDAR_NO_UNIQUE");
	cal_app = gtk_application_new(CAL_APP_ID, G_APPLICATION_HANDLES_OPEN |
				      (unique ? G_APPLICATION_DEFAULT_FLAGS : G_APPLICATION_NON_UNIQUE));
	g_signal_connect(cal_app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(cal_app, "activate", G_CALLBACK(on_activate), NULL);
	g_signal_connect(cal_app, "open", G_CALLBACK(on_open), NULL);
	if (opt_show) {
		/* To the running Calendar if there is one; or this one, once it's up. */
		if (!g_application_register(G_APPLICATION(cal_app), NULL, NULL))
			return 1;
		g_autofree char *arg = g_strdup_printf("%s\t%" G_GINT64_FORMAT, opt_show, opt_at);
		g_action_group_activate_action(G_ACTION_GROUP(cal_app), "show-event", g_variant_new_string(arg));
		if (g_application_get_is_remote(G_APPLICATION(cal_app)))
			return 0;
	}
	int status = g_application_run(G_APPLICATION(cal_app), argc, argv);
	store_flush();
	g_object_unref(cal_app);
	return status;
}
