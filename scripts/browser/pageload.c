/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * pageload: load one page the way G4 Linux's browser does, and say what it cost.
 *
 *   pageload [options] URL
 *     --proxy PORT        through scripts/browser/pageproxy.py on 127.0.0.1:PORT
 *                         (certificate errors are then ignored: a test profile only)
 *     --profile DIR       the browser's data and cache folders (default: a new temporary one)
 *     --store DIR --lists a,b,...   content-rule lists compiled in DIR to use
 *     --ua STRING         another User-Agent ("mobile": the browser's lighter-version one)
 *     --autoplay deny|nosound|allow   (default nosound: muted video may start, as in WebKit)
 *     --no-js             JavaScript off
 *     --feature ID=0|1    a WebKit feature flag (see --list-features)
 *     --no-animations     ask pages for reduced motion (GTK's gtk-enable-animations off)
 *     --settle S          seconds to keep the page open after it has loaded (default 10)
 *     --scroll            scroll a screenful a second while it settles (reading the page)
 *     --timeout S         give up loading after S seconds (default 90)
 *     --size WxH          window size (default 1024x768, the 12-inch PowerBook's)
 *     --old-memory        the browser's memory-pressure points before December 2026
 *     --reload            then reload it, in the same process, and settle again (t_reload)
 *     --snapshot FILE     a picture of the whole page (PNG) when it has settled
 *
 * Prints one line of JSON: load time, CPU time of the web, network and UI processes
 * (when the page had loaded, and at the end), and the web process's memory (PSS).
 * Run under `perf record` to see where the web process's time went (JavaScriptCore or
 * WebCore). With JSC_useJIT=0 in the environment it is a fair stand-in for the G4's
 * interpreter on an x86 machine.
 */
#include <gtk/gtk.h>
#include <webkit2/webkit2.h>
#include <glib/gstdio.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MOBILE_UA "Mozilla/5.0 (iPhone; CPU iPhone OS 18_6 like Mac OS X) AppleWebKit/605.1.15 " \
	"(KHTML, like Gecko) Version/18.6 Mobile/15E148 Safari/604.1"

static gint64 t0, t_loaded, t_reload;
static double settle = 10;
static gboolean scroll, loaded, reload_too;
static const char *snapshot_file;
static int pending_lists;
static WebKitWebView *view;
static const char *url;
static GHashTable *cpu_seen;   /* pid -> last CPU ticks, for processes that may exit */

typedef struct { double web, net, ui; long pss_kb; int webprocs; } Cpu;

static long ticks_of(int pid)
{
	char path[64], buf[1024];
	snprintf(path, sizeof path, "/proc/%d/stat", pid);
	FILE *f = fopen(path, "r");
	if (!f)
		return -1;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	char *p = strrchr(buf, ')');
	if (!p)
		return -1;
	long ut = 0, st = 0;
	/* fields after ")": state ppid ... utime(14) stime(15) */
	if (sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld", &ut, &st) != 2)
		return -1;
	return ut + st;
}

static long pss_of(int pid)
{
	char path[64], line[256];
	snprintf(path, sizeof path, "/proc/%d/smaps_rollup", pid);
	FILE *f = fopen(path, "r");
	long kb = 0;
	if (!f)
		return 0;
	while (fgets(line, sizeof line, f))
		if (sscanf(line, "Pss: %ld kB", &kb) == 1)
			break;
	fclose(f);
	return kb;
}

/* Our children by name: WebKitWebProces(s) and WebKitNetworkPr(ocess). */
static Cpu sample(void)
{
	Cpu c = {0};
	DIR *d = opendir("/proc");
	struct dirent *e;
	int me = getpid();
	while ((e = readdir(d))) {
		int pid = atoi(e->d_name);
		if (pid <= 0)
			continue;
		char path[64], comm[64] = "", buf[512];
		snprintf(path, sizeof path, "/proc/%d/status", pid);
		FILE *f = fopen(path, "r");
		if (!f)
			continue;
		int ppid = -1;
		while (fgets(buf, sizeof buf, f)) {
			sscanf(buf, "Name: %63s", comm);
			if (sscanf(buf, "PPid: %d", &ppid) == 1)
				break;
		}
		fclose(f);
		if (ppid != me)
			continue;
		long t = ticks_of(pid);
		if (t >= 0)
			g_hash_table_insert(cpu_seen, GINT_TO_POINTER(pid), GSIZE_TO_POINTER((gsize)t + 1));
		if (g_str_has_prefix(comm, "WebKitWebProc")) {
			c.pss_kb += pss_of(pid);
			c.webprocs++;
			g_hash_table_insert(cpu_seen, GINT_TO_POINTER(-pid), GINT_TO_POINTER(1));
		} else if (g_str_has_prefix(comm, "WebKitNetwork")) {
			g_hash_table_insert(cpu_seen, GINT_TO_POINTER(-pid), GINT_TO_POINTER(2));
		}
	}
	closedir(d);
	/* Every child seen so far, at its last reading (one that has gone keeps its time). */
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, cpu_seen);
	double hz = sysconf(_SC_CLK_TCK);
	while (g_hash_table_iter_next(&it, &k, &v)) {
		int pid = GPOINTER_TO_INT(k);
		if (pid < 0)
			continue;
		int kind = GPOINTER_TO_INT(g_hash_table_lookup(cpu_seen, GINT_TO_POINTER(-pid)));
		double s = (GPOINTER_TO_SIZE(v) - 1) / hz;
		if (kind == 1)
			c.web += s;
		else if (kind == 2)
			c.net += s;
	}
	long self = ticks_of(me);
	c.ui = self / hz;
	return c;
}

static gboolean poll_cpu(gpointer data)
{
	(void)data;
	sample();
	return G_SOURCE_CONTINUE;
}

static Cpu at_load;
static gboolean finish(gpointer data);

static void on_snapshot(GObject *v, GAsyncResult *res, gpointer data)
{
	g_autoptr(GError) err = NULL;
	cairo_surface_t *s = webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(v), res, &err);
	if (s) {
		cairo_surface_write_to_png(s, snapshot_file);
		cairo_surface_destroy(s);
	} else {
		fprintf(stderr, "pageload: no snapshot: %s\n", err->message);
	}
	snapshot_file = NULL;
	finish(data);
}

static gboolean finish(gpointer data)
{
	const char *why = data;
	/* --snapshot: the whole page as a picture first. */
	if (snapshot_file && !strcmp(why, "ok")) {
		webkit_web_view_get_snapshot(view, WEBKIT_SNAPSHOT_REGION_FULL_DOCUMENT, WEBKIT_SNAPSHOT_OPTIONS_NONE,
					     NULL, on_snapshot, data);
		return G_SOURCE_REMOVE;
	}
	/* --reload: once more in the same page's process, where JavaScriptCore has the
	 * scripts' bytecode from the first time (its CodeCache): the difference is what a
	 * bytecode cache would save. Times on CLOCK_MONOTONIC, for perf record -k. */
	if (reload_too && !t_reload && !strcmp(why, "ok")) {
		t_reload = g_get_monotonic_time();
		loaded = FALSE;
		webkit_web_view_reload(view);
		return G_SOURCE_REMOVE;
	}
	Cpu end = sample();
	if (!loaded)
		at_load = end;
	printf("{\"url\":\"%s\",\"result\":\"%s\",\"load_s\":%.2f,"
	       "\"web_cpu_load_s\":%.2f,\"web_cpu_s\":%.2f,\"net_cpu_s\":%.2f,\"ui_cpu_s\":%.2f,"
	       "\"web_pss_mb\":%.1f,\"webprocs\":%d,\"t_start\":%.6f,\"t_reload\":%.6f,\"t_end\":%.6f}\n",
	       url, why, ((loaded ? t_loaded : g_get_monotonic_time()) - t0) / 1e6,
	       at_load.web, end.web, end.net, end.ui, end.pss_kb / 1024.0, end.webprocs,
	       t0 / 1e6, t_reload / 1e6, g_get_monotonic_time() / 1e6);
	fflush(stdout);
	gtk_main_quit();
	return G_SOURCE_REMOVE;
}

static gboolean scroll_step(gpointer data)
{
	(void)data;
	if (!scroll)
		return G_SOURCE_REMOVE;
	webkit_web_view_evaluate_javascript(view, "window.scrollBy(0, innerHeight * 0.9)", -1,
					    NULL, NULL, NULL, NULL, NULL);
	return G_SOURCE_CONTINUE;
}

static void on_load(WebKitWebView *v, WebKitLoadEvent ev, gpointer data)
{
	(void)v; (void)data;
	if (ev != WEBKIT_LOAD_FINISHED || loaded)
		return;
	loaded = TRUE;
	if (!t_reload) {
		t_loaded = g_get_monotonic_time();
		at_load = sample();
	}
	g_timeout_add(1000, scroll_step, NULL);
	g_timeout_add((guint)(settle * 1000), finish, "ok");
}

static gboolean on_failed(WebKitWebView *v, WebKitLoadEvent ev, char *uri, GError *err, gpointer d)
{
	(void)v; (void)ev; (void)d;
	fprintf(stderr, "pageload: %s: %s\n", uri, err->message);
	return FALSE;
}

static void on_crash(WebKitWebView *v, WebKitWebProcessTerminationReason r, gpointer d)
{
	(void)v; (void)d;
	fprintf(stderr, "pageload: web process ended (%d)\n", r);
	finish("crashed");
}

static void start(void)
{
	t0 = g_get_monotonic_time();
	webkit_web_view_load_uri(view, url);
}

static void on_list(GObject *store, GAsyncResult *res, gpointer data)
{
	WebKitUserContentManager *ucm = data;
	g_autoptr(GError) err = NULL;
	WebKitUserContentFilter *f = webkit_user_content_filter_store_load_finish(
		WEBKIT_USER_CONTENT_FILTER_STORE(store), res, &err);
	if (f) {
		webkit_user_content_manager_add_filter(ucm, f);
		webkit_user_content_filter_unref(f);
	} else {
		fprintf(stderr, "pageload: list not loaded: %s\n", err->message);
		exit(3);
	}
	if (--pending_lists == 0)
		start();
}

int main(int argc, char **argv)
{
	const char *profile = NULL, *store = NULL, *lists = NULL, *ua = NULL, *autoplay = "nosound";
	int proxy = 0, width = 1024, height = 768;
	double timeout = 90;
	gboolean js = TRUE, no_anim = FALSE, list_features = FALSE, old_memory = FALSE;
	GPtrArray *features = g_ptr_array_new();
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
#define ARG(name) (!strcmp(a, name) && next && ++i)
		if (ARG("--proxy")) proxy = atoi(next);
		else if (ARG("--profile")) profile = next;
		else if (ARG("--store")) store = next;
		else if (ARG("--lists")) lists = next;
		else if (ARG("--ua")) ua = !strcmp(next, "mobile") ? MOBILE_UA : next;
		else if (ARG("--autoplay")) autoplay = next;
		else if (ARG("--settle")) settle = atof(next);
		else if (ARG("--timeout")) timeout = atof(next);
		else if (ARG("--feature")) g_ptr_array_add(features, (char *)next);
		else if (ARG("--size")) sscanf(next, "%dx%d", &width, &height);
		else if (ARG("--snapshot")) snapshot_file = next;
		else if (!strcmp(a, "--no-js")) js = FALSE;
		else if (!strcmp(a, "--scroll")) scroll = TRUE;
		else if (!strcmp(a, "--no-animations")) no_anim = TRUE;
		else if (!strcmp(a, "--old-memory")) old_memory = TRUE;
		else if (!strcmp(a, "--reload")) reload_too = TRUE;
		else if (!strcmp(a, "--list-features")) list_features = TRUE;
		else url = a;
#undef ARG
	}
	if (!url && !list_features) {
		fprintf(stderr, "usage: pageload [options] URL (see the source)\n");
		return 2;
	}
	gtk_init(&argc, &argv);
	cpu_seen = g_hash_table_new(NULL, NULL);
	if (no_anim)
		g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);

	g_autofree char *tmp = profile ? NULL : g_dir_make_tmp("pageload-XXXXXX", NULL);
	g_autofree char *data = g_build_filename(profile ? profile : tmp, "data", NULL);
	g_autofree char *cache = g_build_filename(profile ? profile : tmp, "cache", NULL);
	WebKitWebsiteDataManager *dm = webkit_website_data_manager_new(
		"base-data-directory", data, "base-cache-directory", cache, NULL);
	webkit_website_data_manager_set_itp_enabled(dm, TRUE);
	if (proxy) {
		g_autofree char *p = g_strdup_printf("http://127.0.0.1:%d", proxy);
		WebKitNetworkProxySettings *ps = webkit_network_proxy_settings_new(p, NULL);
		webkit_website_data_manager_set_network_proxy_settings(dm, WEBKIT_NETWORK_PROXY_MODE_CUSTOM, ps);
		webkit_network_proxy_settings_free(ps);
		webkit_website_data_manager_set_tls_errors_policy(dm, WEBKIT_TLS_ERRORS_POLICY_IGNORE);
	}
	/* As the browser: tidying up against half the machine's memory, from 60% and 80%
	 * (--old-memory: the browser's 400 MB, 0.33 and 0.5 before December 2026). */
	guint64 ram_mb = (guint64)sysconf(_SC_PHYS_PAGES) * (guint64)sysconf(_SC_PAGESIZE) / (1024 * 1024);
	WebKitMemoryPressureSettings *mem = webkit_memory_pressure_settings_new();
	webkit_memory_pressure_settings_set_memory_limit(mem, old_memory ? 400 : MAX(ram_mb / 2, 256));
	webkit_memory_pressure_settings_set_conservative_threshold(mem, old_memory ? 0.33 : 0.6);
	webkit_memory_pressure_settings_set_strict_threshold(mem, old_memory ? 0.5 : 0.8);
	WebKitWebContext *ctx = WEBKIT_WEB_CONTEXT(g_object_new(WEBKIT_TYPE_WEB_CONTEXT,
		"website-data-manager", dm, "memory-pressure-settings", mem, NULL));
	webkit_memory_pressure_settings_free(mem);
	g_mkdir_with_parents(data, 0700);
	g_autofree char *cookies = g_build_filename(data, "cookies.sqlite", NULL);
	WebKitCookieManager *cm = webkit_website_data_manager_get_cookie_manager(dm);
	webkit_cookie_manager_set_persistent_storage(cm, cookies, WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
	webkit_cookie_manager_set_accept_policy(cm, WEBKIT_COOKIE_POLICY_ACCEPT_NO_THIRD_PARTY);

	WebKitSettings *s = webkit_settings_new();
	webkit_settings_set_hardware_acceleration_policy(s, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
	webkit_settings_set_enable_webgl(s, FALSE);
	webkit_settings_set_enable_smooth_scrolling(s, FALSE);
	webkit_settings_set_media_playback_requires_user_gesture(s, TRUE);
	webkit_settings_set_enable_page_cache(s, TRUE);
	webkit_settings_set_enable_javascript(s, js);
	if (ua)
		webkit_settings_set_user_agent(s, ua);
	WebKitFeatureList *all = webkit_settings_get_all_features();
	if (list_features) {
		for (gsize i = 0; i < webkit_feature_list_get_length(all); i++) {
			WebKitFeature *f = webkit_feature_list_get(all, i);
			printf("%s\t%d\t%s\n", webkit_feature_get_identifier(f),
			       webkit_settings_get_feature_enabled(s, f), webkit_feature_get_name(f));
		}
		return 0;
	}
	for (guint k = 0; k < features->len; k++) {
		g_auto(GStrv) kv = g_strsplit(features->pdata[k], "=", 2);
		gboolean found = FALSE;
		for (gsize i = 0; i < webkit_feature_list_get_length(all); i++) {
			WebKitFeature *f = webkit_feature_list_get(all, i);
			if (!g_strcmp0(webkit_feature_get_identifier(f), kv[0])) {
				webkit_settings_set_feature_enabled(s, f, kv[1] && atoi(kv[1]));
				found = TRUE;
			}
		}
		if (!found) {
			fprintf(stderr, "pageload: no feature %s\n", kv[0]);
			return 2;
		}
	}
	WebKitAutoplayPolicy ap = !strcmp(autoplay, "deny") ? WEBKIT_AUTOPLAY_DENY :
		!strcmp(autoplay, "allow") ? WEBKIT_AUTOPLAY_ALLOW : WEBKIT_AUTOPLAY_ALLOW_WITHOUT_SOUND;
	WebKitWebsitePolicies *pol = webkit_website_policies_new_with_policies("autoplay", ap, NULL);
	WebKitUserContentManager *ucm = webkit_user_content_manager_new();

	GtkWidget *w = gtk_offscreen_window_new();
	gtk_window_set_default_size(GTK_WINDOW(w), width, height);
	view = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW, "web-context", ctx, "settings", s,
		"user-content-manager", ucm, "website-policies", pol, NULL));
	gtk_container_add(GTK_CONTAINER(w), GTK_WIDGET(view));
	gtk_widget_show_all(w);
	g_signal_connect(view, "load-changed", G_CALLBACK(on_load), NULL);
	g_signal_connect(view, "load-failed", G_CALLBACK(on_failed), NULL);
	g_signal_connect(view, "web-process-terminated", G_CALLBACK(on_crash), NULL);
	g_timeout_add(500, poll_cpu, NULL);
	g_timeout_add((guint)(timeout * 1000), finish, "timeout");

	if (store && lists && *lists) {
		WebKitUserContentFilterStore *st = webkit_user_content_filter_store_new(store);
		g_auto(GStrv) ids = g_strsplit(lists, ",", -1);
		pending_lists = g_strv_length(ids);
		for (int i = 0; ids[i]; i++)
			webkit_user_content_filter_store_load(st, ids[i], NULL, on_list, ucm);
	} else {
		start();
	}
	gtk_main();
	if (tmp) {
		g_autofree char *cmd = g_strdup_printf("rm -rf '%s'", tmp);
		if (system(cmd)) {}
	}
	return 0;
}
