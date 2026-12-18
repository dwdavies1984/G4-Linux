/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * compile-blocklists: turn the browser's content-rule lists (JSON) into WebKit's compiled
 * form, once, when the package is built, so a G4 never has to at first launch.
 *
 *   compile-blocklists STORE-DIR LIST.json...
 *
 * Each LIST.json is compiled into STORE-DIR under its file name without ".json"
 * (g4-ads.json -> identifier "g4-ads"). The compiled files are in the CPU's byte order
 * (WebKit writes its headers and bytecode as they are in memory), so this has to run
 * as PowerPC code for a PowerPC system: in the build root, under qemu-ppc.
 * Prints each list's time; exits non-zero if any list fails.
 */
#include <webkit2/webkit2.h>
#include <stdio.h>
#include <string.h>

static GMainLoop *loop;
static int pending, failed;

typedef struct {
	char *id;
	gint64 t0;
	gsize bytes;
} Job;

static void on_saved(GObject *store, GAsyncResult *res, gpointer data)
{
	Job *job = data;
	g_autoptr(GError) err = NULL;
	WebKitUserContentFilter *f = webkit_user_content_filter_store_save_finish(
		WEBKIT_USER_CONTENT_FILTER_STORE(store), res, &err);
	double s = (g_get_monotonic_time() - job->t0) / 1e6;
	if (f) {
		printf("%-16s %8zu bytes of rules  compiled in %.2f s\n", job->id, job->bytes, s);
		webkit_user_content_filter_unref(f);
	} else {
		fprintf(stderr, "compile-blocklists: %s: %s\n", job->id, err->message);
		failed = 1;
	}
	fflush(stdout);
	g_free(job->id);
	g_free(job);
	if (--pending == 0)
		g_main_loop_quit(loop);
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: compile-blocklists STORE-DIR LIST.json...\n");
		return 2;
	}
	loop = g_main_loop_new(NULL, FALSE);
	g_autoptr(WebKitUserContentFilterStore) store = webkit_user_content_filter_store_new(argv[1]);
	/* One at a time: WebKit compiles a store's lists on one queue anyway, and each
	 * list's time is then its own. */
	for (int i = 2; i < argc; i++) {
		char *json;
		gsize len;
		g_autoptr(GError) err = NULL;
		if (!g_file_get_contents(argv[i], &json, &len, &err)) {
			fprintf(stderr, "compile-blocklists: %s\n", err->message);
			return 1;
		}
		g_autofree char *base = g_path_get_basename(argv[i]);
		if (g_str_has_suffix(base, ".json"))
			base[strlen(base) - 5] = 0;
		Job *job = g_new0(Job, 1);
		job->id = g_strdup(base);
		job->bytes = len;
		job->t0 = g_get_monotonic_time();
		pending = 1;
		g_autoptr(GBytes) bytes = g_bytes_new_take(json, len);
		webkit_user_content_filter_store_save(store, job->id, bytes, NULL, on_saved, job);
		g_main_loop_run(loop);
	}
	return failed;
}
