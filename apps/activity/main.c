/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-activity: G4 Linux's Activity Monitor.
 *
 *   g4-activity              show it (a second one brings the first to the front)
 *   g4-activity --bench N    time N samples, with no window, and say what one costs
 *
 * The first g4-activity stays running; a later one asks it (over D-Bus) to come to the
 * front, and exits. */
#include "activity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

GtkApplication *act_app;

static void usage(void)
{
	printf("Usage: g4-activity [--bench N]\n"
	       "See what this Mac is doing: every process, and the processor, memory, energy,\n"
	       "disks and network.\n\n"
	       "      --bench N   take N samples with no window, and say what one costs\n"
	       "      --version   say which version this is\n");
}

static double cpu_seconds(void)
{
	struct rusage r;
	getrusage(RUSAGE_SELF, &r);
	return r.ru_utime.tv_sec + r.ru_stime.tv_sec + (r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1e6;
}

/* What a sample costs: N of them, a tenth of a second apart (so each sees a little
 * change, as the real ones do), timed by the processor time they take. */
static int bench(int n)
{
	const char *needs = g_getenv("G4_ACTIVITY_BENCH_NEEDS");
	act_needs = needs ? atoi(needs) : 0;        /* 0: the CPU view's; 7: everything */
	procs_init();
	sys_init();
	double c0 = cpu_seconds();
	gint64 t0 = g_get_monotonic_time();
	procs_sample();
	sys_sample(0);
	double first_cpu = cpu_seconds() - c0, first_wall = (g_get_monotonic_time() - t0) / 1e3;
	double cpu = 0, wall = 0, worst = 0, procs_cpu = 0;
	for (int i = 0; i < n; i++) {
		g_usleep(100000);
		double c = cpu_seconds();
		gint64 t = g_get_monotonic_time();
		procs_sample();
		procs_cpu += cpu_seconds() - c;
		sys_sample(proc_totals.interval);
		double used = cpu_seconds() - c;
		cpu += used;
		wall += (g_get_monotonic_time() - t) / 1e3;
		worst = MAX(worst, used);
	}
	printf("g4-activity --bench: %d processes (%d threads), %d kernel threads; reading %s\n",
	       proc_totals.processes, proc_totals.threads, proc_totals.kthreads,
	       act_needs == NEED_ALL ? "everything (as the Energy view, at worst)" : act_needs ? "some" : "what the CPU view needs");
	printf("  first sample (names, users, icons): %.1f ms processor, %.1f ms elapsed\n", first_cpu * 1e3, first_wall);
	printf("  each sample after: %.0f µs processor (worst %.0f µs), %.0f µs elapsed, over %d samples\n",
	       n ? cpu / n * 1e6 : 0, worst * 1e6, n ? wall / n * 1e3 : 0, n);
	printf("  of which the processes: %.0f µs; the rest (processor, memory, disks, network, power): %.0f µs\n",
	       n ? procs_cpu / n * 1e6 : 0, n ? (cpu - procs_cpu) / n * 1e6 : 0);
	printf("  at one sample every 5 s (2 s): %.3f%% (%.3f%%) of one processor\n", n ? cpu / n / 5 * 100 : 0,
	       n ? cpu / n / 2 * 100 : 0);
	return 0;
}

static void on_startup(GApplication *app, gpointer data)
{
	(void)app;
	(void)data;
	gdk_set_program_class("Activity Monitor");    /* again, in case starting GTK reset it */
	act_startup();
}

static void on_activate(GApplication *app, gpointer data)
{
	(void)app;
	(void)data;
	act_present();
}

/* Is there a session bus to find the running Activity Monitor on? Without one, GLib
 * would try to start one (dbus-launch), which is slow and leaves it behind. */
static gboolean have_session_bus(void)
{
	if (g_getenv("DBUS_SESSION_BUS_ADDRESS"))
		return TRUE;
	g_autofree char *bus = g_build_filename(g_get_user_runtime_dir(), "bus", NULL);
	return g_file_test(bus, G_FILE_TEST_EXISTS);
}

int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			usage();
			return 0;
		}
		if (!strcmp(argv[i], "--version")) {
			printf("Activity Monitor %s (g4-activity), for G4 Linux\n", ACT_VERSION);
			return 0;
		}
		if (!strcmp(argv[i], "--bench"))
			return bench(i + 1 < argc ? MAX(1, atoi(argv[i + 1])) : 30);
		fprintf(stderr, "g4-activity: unknown option %s (try --help)\n", argv[i]);
		return 2;
	}
	/* WM_CLASS ("g4-activity", "Activity Monitor"): the menu bar calls it Activity Monitor. */
	g_set_prgname("g4-activity");
	g_set_application_name("Activity Monitor");
	gdk_set_program_class("Activity Monitor");
	gboolean unique = have_session_bus() && !g_getenv("G4_ACTIVITY_NO_UNIQUE");
	act_app = gtk_application_new(ACT_APP_ID, unique ? G_APPLICATION_DEFAULT_FLAGS : G_APPLICATION_NON_UNIQUE);
	g_signal_connect(act_app, "startup", G_CALLBACK(on_startup), NULL);
	g_signal_connect(act_app, "activate", G_CALLBACK(on_activate), NULL);
	int status = g_application_run(G_APPLICATION(act_app), 1, argv);
	g_object_unref(act_app);
	return status;
}
