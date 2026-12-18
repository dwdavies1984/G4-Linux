/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Activity Monitor's window: the toolbar (Quit, Inspect, the action menu, the five
 * views and the search box), the table of processes, the panel under it, and the
 * settings it keeps (~/.config/g4linux/activity.conf).
 *
 * The table is a list store sorted by GTK. Each process's row is set only where what it
 * shows has changed, rows come and go with processes, and nothing in the table is
 * touched while the window is hidden; numbers are made into text only for the rows on
 * screen, as they are drawn. */
#include "activity.h"
#define G4MENU_OWN_KEYS   /* (on_key reads them: Command or Control) */
#include "g4menu.h"

#include <glib-unix.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The list store's columns. */
enum {
	C_PID, C_START, C_ICON, C_NAME, C_KEY, C_USER, C_CPU, C_TIME, C_THREADS,
	C_MEM, C_PRIV, C_SHARED, C_ENERGY, C_AVG, C_READ, C_WRITTEN, C_ALTIVEC, N_C
};
/* The table's columns. */
enum { V_NAME, V_CPU, V_TIME, V_THREADS, V_MEM, V_PRIV, V_SHARED, V_ENERGY, V_AVG, V_WRITTEN, V_READ, V_PID, V_USER, V_ALTIVEC, N_V };
enum { SHOW_MINE, SHOW_ALL, SHOW_OTHERS };

static const struct {
	const char *title;
	int store_col, width;
} VCOLS[N_V] = {
	{"Process Name", C_KEY, 230}, {"% CPU", C_CPU, 70}, {"CPU Time", C_TIME, 86}, {"Threads", C_THREADS, 70},
	{"Memory", C_MEM, 92}, {"Private Memory", C_PRIV, 116}, {"Shared Memory", C_SHARED, 112},
	{"Energy Impact", C_ENERGY, 108}, {"Avg Energy Impact", C_AVG, 136}, {"Bytes Written", C_WRITTEN, 112},
	{"Bytes Read", C_READ, 100}, {"PID", C_PID, 64}, {"User", C_USER, 96}, {"% AltiVec", C_ALTIVEC, 84},
};

/* Each view's columns, in order, and what it sorts by at first. The Network view has
 * no per-process numbers: Linux can't say cheaply which process sent what, so it keeps
 * the processor's, and the panel under it has each interface's. */
static const int TAB_COLS[N_TABS][8] = {
	{V_NAME, V_CPU, V_TIME, V_THREADS, V_ALTIVEC, V_PID, V_USER, -1},     /* (% AltiVec where the Mac has % GPU) */
	{V_NAME, V_MEM, V_PRIV, V_SHARED, V_THREADS, V_PID, V_USER, -1},
	{V_NAME, V_ENERGY, V_AVG, V_CPU, V_PID, V_USER, -1},
	{V_NAME, V_WRITTEN, V_READ, V_PID, V_USER, -1},
	{V_NAME, V_CPU, V_THREADS, V_PID, V_USER, -1},
};
static const int TAB_SORT[N_TABS] = {C_CPU, C_MEM, C_ENERGY, C_WRITTEN, C_CPU};
static const char *TAB_NAMES[N_TABS] = {"CPU", "Memory", "Energy", "Disk", "Network"};
static const char *SHOW_TITLES[3] = {"My Processes", "All Processes", "Other Users' Processes"};
static const char *const SHOW_KEYS[3] = {"mine", "all", "others"};     /* (activity.conf's "processes") */

/* What a row shows, to set only what has changed. The rows are places in the table,
 * not processes: each sample the processes are sorted here and each place is given
 * the one now there, so a process that moves up redraws only the rows it passes,
 * where a sorted GTK list redraws the whole table (on a G4, 80 ms a sample). */
typedef struct {
	GtkTreeIter iter;
	int pid;
	unsigned long long start;
	double cpu, time, energy, avg, altivec;
	int threads;
	guint64 mem, priv, shared;
	gint64 rd, wr;
	const char *user;
} Row;

static struct {
	GtkWindow *win;
	GtkWidget *tree, *search, *seg[N_TABS], *stop, *info, *gear;
	GtkListStore *store;
	GtkTreeSelection *sel;
	GtkTreeViewColumn *cols[N_V];
	GtkCssProvider *css;
	int tab, show, interval, width, height;
	gboolean altivec_shown;     /* the % AltiVec column: once its helper has answered */
	gboolean show_chosen;       /* which processes: kept only once the person has chosen */
	int sort_col[N_TABS];
	GtkSortType sort_order[N_TABS];
	guint timer, first_timer;
	gboolean hidden, syncing;
	char *filter;               /* folded to lower case; NULL: none */
	GPtrArray *slots;           /* Row: the table's rows, top to bottom */
	uid_t me;
} W;

/* act_app: main.c */
static void sync_rows(void);
static void set_tab(int tab);
static void show_columns(int tab);
static void set_needs(void);
static void menus_sync(void);

/* ---- Small things ---- */

void act_add_class(GtkWidget *w, const char *c)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), c);
}

char *format_bytes(double b)
{
	if (b < 1024)
		return g_strdup_printf("%.0f bytes", b);
	if (b < 1024 * 1024)
		return g_strdup_printf("%.1f KB", b / 1024);
	if (b < 1024.0 * 1024 * 1024)
		return g_strdup_printf("%.1f MB", b / (1024 * 1024));
	return g_strdup_printf("%.2f GB", b / (1024.0 * 1024 * 1024));
}

char *format_time(double s)
{
	if (s < 60)
		return g_strdup_printf("%.2f", s);
	if (s < 3600)
		return g_strdup_printf("%d:%05.2f", (int)(s / 60), fmod(s, 60));
	return g_strdup_printf("%d:%02d:%02d", (int)(s / 3600), (int)fmod(s / 60, 60), (int)fmod(s, 60));
}

int act_interval(void)
{
	return W.interval;
}

gboolean act_has_window(void)
{
	return W.win != NULL;
}

/* An icon by name (or a file), SIZE pixels square; NULL if there's none. Kept. */
GdkPixbuf *act_icon(const char *name, int size)
{
	static GHashTable *cache;
	if (!name || !*name)
		return NULL;
	if (!cache)
		cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_object_unref);
	g_autofree char *key = g_strdup_printf("%d:%s", size, name);
	GdkPixbuf *pb = g_hash_table_lookup(cache, key);
	if (pb)
		return pb;
	if (g_path_is_absolute(name))
		pb = gdk_pixbuf_new_from_file_at_size(name, size, size, NULL);
	else
		pb = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), name, size, GTK_ICON_LOOKUP_FORCE_SIZE, NULL);
	if (pb)
		g_hash_table_insert(cache, g_steal_pointer(&key), pb);
	return pb;
}

/* ---- Settings ---- */

static char *settings_file(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "activity.conf", NULL);
}

static void settings_load(void)
{
	W.tab = TAB_CPU;
	W.show = SHOW_ALL;          /* as the Mac's: whatever is using the processor, whoever runs it */
	W.interval = 5;             /* as the Mac's "Normally": a G4 has no processor to spare */
	for (int t = 0; t < N_TABS; t++) {
		W.sort_col[t] = TAB_SORT[t];
		W.sort_order[t] = GTK_SORT_DESCENDING;
	}
	g_autofree char *file = settings_file();
	g_autoptr(GKeyFile) kf = g_key_file_new();
	if (!g_key_file_load_from_file(kf, file, G_KEY_FILE_NONE, NULL))
		return;
	int v = g_key_file_get_integer(kf, "Activity", "view", NULL);
	W.tab = CLAMP(v, 0, N_TABS - 1);
	/* "processes" is written only when the person chooses. (The old "show" was written with
	 * every setting, so its 0, My Processes, may be no one's choice; 1 or 2 was.) */
	g_autofree char *chosen = g_key_file_get_string(kf, "Activity", "processes", NULL);
	for (int i = 0; chosen && i < 3; i++)
		if (!strcmp(chosen, SHOW_KEYS[i])) {
			W.show = i;
			W.show_chosen = TRUE;
		}
	v = g_key_file_get_integer(kf, "Activity", "show", NULL);
	if (!chosen && (v == SHOW_ALL || v == SHOW_OTHERS)) {
		W.show = v;
		W.show_chosen = TRUE;
	}
	v = g_key_file_get_integer(kf, "Activity", "interval", NULL);
	if (v == 1 || v == 2 || v == 5)
		W.interval = v;
	W.width = g_key_file_get_integer(kf, "Activity", "width", NULL);
	W.height = g_key_file_get_integer(kf, "Activity", "height", NULL);
	for (int t = 0; t < N_TABS; t++) {
		g_autofree char *k = g_strdup_printf("sort-%s", TAB_NAMES[t]);
		g_autofree char *s = g_key_file_get_string(kf, "Activity", k, NULL);
		int col;
		char order;
		if (s && sscanf(s, "%d%c", &col, &order) == 2 && col >= 0 && col < N_C && col != C_ICON && col != C_NAME) {
			W.sort_col[t] = col;
			W.sort_order[t] = order == 'a' ? GTK_SORT_ASCENDING : GTK_SORT_DESCENDING;
		}
	}
}

static void settings_save(void)
{
	g_autofree char *file = settings_file();
	g_autofree char *dir = g_path_get_dirname(file);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) kf = g_key_file_new();
	g_key_file_load_from_file(kf, file, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_integer(kf, "Activity", "view", W.tab);
	g_key_file_remove_key(kf, "Activity", "show", NULL);
	if (W.show_chosen)
		g_key_file_set_string(kf, "Activity", "processes", SHOW_KEYS[W.show]);
	g_key_file_set_integer(kf, "Activity", "interval", W.interval);
	if (W.width > 0) {
		g_key_file_set_integer(kf, "Activity", "width", W.width);
		g_key_file_set_integer(kf, "Activity", "height", W.height);
	}
	for (int t = 0; t < N_TABS; t++) {
		g_autofree char *k = g_strdup_printf("sort-%s", TAB_NAMES[t]);
		g_autofree char *s = g_strdup_printf("%d%c", W.sort_col[t], W.sort_order[t] == GTK_SORT_ASCENDING ? 'a' : 'd');
		g_key_file_set_string(kf, "Activity", k, s);
	}
	g_key_file_save_to_file(kf, file, NULL);
}

/* ---- The rows ---- */

static gboolean ascii_contains(const char *hay, const char *needle)
{
	if (!hay)
		return FALSE;
	size_t n = strlen(needle);
	for (; *hay; hay++)
		if (!g_ascii_strncasecmp(hay, needle, n))
			return TRUE;
	return FALSE;
}

static gboolean wanted(Proc *p)
{
	if (p->kthread)
		return FALSE;
	if (W.show == SHOW_MINE && p->uid != W.me)
		return FALSE;
	if (W.show == SHOW_OTHERS && p->uid == W.me)
		return FALSE;
	if (!W.filter)
		return TRUE;
	char pid[16];
	snprintf(pid, sizeof pid, "%d", p->pid);
	return strstr(p->key, W.filter) || ascii_contains(p->comm, W.filter) || ascii_contains(p->user, W.filter)
	       || g_str_has_prefix(pid, W.filter);
}

/* The store's columns the view on show needs: its own, and what it sorts by. Only these
 * are kept up to date, so a row changes (and is drawn again) only when something on show
 * has; choosing another view brings the rest up to date. */
static guint32 view_mask(void)
{
	guint32 m = 1u << C_KEY;
	for (int i = 0; TAB_COLS[W.tab][i] >= 0; i++)
		m |= 1u << VCOLS[TAB_COLS[W.tab][i]].store_col;
	return m | 1u << W.sort_col[W.tab];
}

/* Sets what has changed in a row, of what is on show (everything if ALL). */
static void set_row(Proc *p, Row *r, gboolean all, guint32 mask)
{
	int cols[N_C];
	GValue vals[N_C];
	int n = 0;
	memset(vals, 0, sizeof vals);
	/* If COL is wanted and its value differs from what the row has, set it and note it. */
#define SET(col, type, setter, field, v)                             \
	do {                                                         \
		if ((all || (mask & (1u << (col)))) && (all || r->field != (v))) { \
			cols[n] = col;                               \
			g_value_init(&vals[n], type);                \
			setter(&vals[n], v);                         \
			n++;                                         \
			r->field = (v);                              \
		}                                                    \
	} while (0)
	double cpu = round(p->cpu * 10) / 10, time = round(p->ticks * 100.0 / proc_hz) / 100;
	double energy = round(p->energy * 10) / 10, avg = round(p->avg_energy * 10) / 10;
	double altivec = round(p->altivec * 10) / 10;
	guint64 priv = p->rss - p->shared;
	if (all) {
		r->pid = p->pid;
		r->start = p->start;
		const int fixed[] = {C_PID, C_START, C_ICON, C_NAME, C_KEY};
		for (int i = 0; i < 5; i++)
			cols[n + i] = fixed[i];
		g_value_init(&vals[n], G_TYPE_INT);
		g_value_set_int(&vals[n++], p->pid);
		g_value_init(&vals[n], G_TYPE_UINT64);
		g_value_set_uint64(&vals[n++], p->start);
		g_value_init(&vals[n], GDK_TYPE_PIXBUF);
		g_value_set_object(&vals[n++], act_icon(p->icon, 16));
		g_value_init(&vals[n], G_TYPE_STRING);
		g_value_set_string(&vals[n++], p->name);
		g_value_init(&vals[n], G_TYPE_STRING);
		g_value_set_string(&vals[n++], p->key);
	}
	SET(C_USER, G_TYPE_STRING, g_value_set_string, user, p->user);
	SET(C_CPU, G_TYPE_DOUBLE, g_value_set_double, cpu, cpu);
	SET(C_TIME, G_TYPE_DOUBLE, g_value_set_double, time, time);
	SET(C_THREADS, G_TYPE_INT, g_value_set_int, threads, p->threads);
	SET(C_MEM, G_TYPE_UINT64, g_value_set_uint64, mem, p->rss);
	SET(C_PRIV, G_TYPE_UINT64, g_value_set_uint64, priv, priv);
	SET(C_SHARED, G_TYPE_UINT64, g_value_set_uint64, shared, p->shared);
	SET(C_ENERGY, G_TYPE_DOUBLE, g_value_set_double, energy, energy);
	SET(C_AVG, G_TYPE_DOUBLE, g_value_set_double, avg, avg);
	SET(C_ALTIVEC, G_TYPE_DOUBLE, g_value_set_double, altivec, altivec);
	SET(C_READ, G_TYPE_INT64, g_value_set_int64, rd, p->rd);
	SET(C_WRITTEN, G_TYPE_INT64, g_value_set_int64, wr, p->wr);
#undef SET
	if (!n)
		return;
	gtk_list_store_set_valuesv(W.store, &r->iter, cols, vals, n);
	for (int i = 0; i < n; i++)
		g_value_unset(&vals[i]);
}

static void on_gone(Proc *p)
{
	(void)p;            /* (its row goes at the next sync) */
}

static gboolean numeric(int col)
{
	return col != C_KEY && col != C_USER && col != C_PID;
}

/* The order of the table: by the sorted column, as shown (a tenth of a per cent), then by
 * name and PID, the same way up whichever way the column is sorted. */
static int cmp_num(double x, double y)
{
	return x < y ? -1 : x > y;
}

static int compare(const void *pa, const void *pb)
{
	const Proc *a = *(Proc *const *)pa, *b = *(Proc *const *)pb;
	int col = W.sort_col[W.tab], r = 0;
	switch (col) {
	case C_KEY: r = g_strcmp0(a->key, b->key); break;
	case C_USER: r = g_strcmp0(a->user, b->user); break;
	case C_PID: r = cmp_num(a->pid, b->pid); break;
	case C_CPU: r = cmp_num(round(a->cpu * 10), round(b->cpu * 10)); break;
	case C_TIME: r = cmp_num(a->ticks, b->ticks); break;
	case C_THREADS: r = cmp_num(a->threads, b->threads); break;
	case C_MEM: r = cmp_num(a->rss, b->rss); break;
	case C_PRIV: r = cmp_num(a->rss - a->shared, b->rss - b->shared); break;
	case C_SHARED: r = cmp_num(a->shared, b->shared); break;
	case C_ENERGY: r = cmp_num(round(a->energy * 10), round(b->energy * 10)); break;
	case C_AVG: r = cmp_num(round(a->avg_energy * 10), round(b->avg_energy * 10)); break;
	case C_ALTIVEC: r = cmp_num(round(a->altivec * 10), round(b->altivec * 10)); break;
	case C_READ: r = cmp_num(a->rd, b->rd); break;
	case C_WRITTEN: r = cmp_num(a->wr, b->wr); break;
	}
	if (W.sort_order[W.tab] == GTK_SORT_DESCENDING)
		r = -r;
	if (r || col == C_PID)
		return r;
	if (col != C_KEY && (r = g_strcmp0(a->key, b->key)))
		return r;
	return cmp_num(a->pid, b->pid);
}

static void sync_rows(void)
{
	if (!W.store || W.hidden)
		return;
	guint32 mask = view_mask();
	/* The processes on show, in order. */
	GPtrArray *on = g_ptr_array_new();
	GHashTableIter it;
	gpointer k, v;
	g_hash_table_iter_init(&it, procs_table());
	while (g_hash_table_iter_next(&it, &k, &v))
		if (wanted(v))
			g_ptr_array_add(on, v);
	g_ptr_array_sort(on, compare);
	/* Which is chosen, to keep it chosen wherever it goes. */
	int sel_pid = 0;
	unsigned long long sel_start = 0;
	GtkTreeIter sel_it;
	int sel_at = -1;
	if (gtk_tree_selection_get_selected(W.sel, NULL, &sel_it)) {
		guint64 st;
		gtk_tree_model_get(GTK_TREE_MODEL(W.store), &sel_it, C_PID, &sel_pid, C_START, &st, -1);
		sel_start = st;
	}
	/* As many rows as processes: new ones at the end, spare ones off the end. */
	while (W.slots->len < on->len) {
		Row *r = g_new0(Row, 1);
		gtk_list_store_append(W.store, &r->iter);
		g_ptr_array_add(W.slots, r);
	}
	while (W.slots->len > on->len) {
		Row *r = W.slots->pdata[W.slots->len - 1];
		gtk_list_store_remove(W.store, &r->iter);
		g_ptr_array_remove_index(W.slots, W.slots->len - 1);
		g_free(r);
	}
	/* Each row given its process: all of it if another was there, else what changed. */
	for (guint i = 0; i < on->len; i++) {
		Proc *p = on->pdata[i];
		Row *r = W.slots->pdata[i];
		set_row(p, r, r->pid != p->pid || r->start != p->start, mask);
		if (p->pid == sel_pid && p->start == sel_start)
			sel_at = i;
	}
	g_ptr_array_unref(on);
	W.syncing = TRUE;
	if (sel_at >= 0)
		gtk_tree_selection_select_iter(W.sel, &((Row *)W.slots->pdata[sel_at])->iter);
	else if (sel_pid)
		gtk_tree_selection_unselect_all(W.sel);
	W.syncing = FALSE;
	gboolean any = gtk_tree_selection_get_selected(W.sel, NULL, NULL);
	gtk_widget_set_sensitive(W.stop, any);
	gtk_widget_set_sensitive(W.info, any);
	menus_sync();
}

/* The selected process: its PID and start time. */
static gboolean selected(int *pid, unsigned long long *start)
{
	GtkTreeModel *m;
	GtkTreeIter it;
	if (!gtk_tree_selection_get_selected(W.sel, &m, &it))
		return FALSE;
	guint64 s;
	gtk_tree_model_get(m, &it, C_PID, pid, C_START, &s, -1);
	*start = s;
	return TRUE;
}

/* ---- Sampling ---- */

/* What the view on show needs read; when the window is hidden, only what the graphs do. */
static void set_needs(void)
{
	static const int needs[N_TABS] = {0, NEED_MEMORY, NEED_IO | NEED_POWER, NEED_IO, 0};
	act_needs = W.hidden ? 0 : needs[W.tab];
}

static void sample(void)
{
	set_needs();
	procs_sample();
	sys_sample(proc_totals.interval);
	if (sys.have_altivec != W.altivec_shown && W.tree)
		show_columns(W.tab);        /* (the helper has answered, or given up) */
	sync_rows();
	panels_update();
	inspect_update();
}

/* Processor time this thread has used, in microseconds (for G4_ACTIVITY_DEBUG). */
static gint64 thread_us(void)
{
	struct timespec t;
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return (gint64)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static gint64 draw_us, draw_start;
static int draws;

static gboolean on_tick(gpointer u)
{
	(void)u;
	gint64 t = thread_us();
	sample();
	if (g_getenv("G4_ACTIVITY_DEBUG")) {
		/* What this sample took, and what drawing took since the last. */
		printf("cost: sample %" G_GINT64_FORMAT " µs; drawing %" G_GINT64_FORMAT " µs in %d frames\n",
		       thread_us() - t, draw_us, draws);
		fflush(stdout);
		draw_us = 0;
		draws = 0;
	}
	return G_SOURCE_CONTINUE;
}

static gboolean on_draw_start(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w;
	(void)cr;
	(void)u;
	draw_start = thread_us();
	return FALSE;
}

static gboolean on_draw_end(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w;
	(void)cr;
	(void)u;
	draw_us += thread_us() - draw_start;
	draws++;
	return FALSE;
}

/* The first numbers need two samples: the second comes soon after the first. */
static gboolean on_first(gpointer u)
{
	(void)u;
	W.first_timer = 0;
	sample();
	return G_SOURCE_REMOVE;
}

static void restart_timer(void)
{
	if (W.timer)
		g_source_remove(W.timer);
	W.timer = g_timeout_add_seconds(W.interval, on_tick, NULL);
}

/* ---- The table's cells: text made only for the rows drawn ---- */

static gboolean odd_row(GtkTreeModel *m, GtkTreeIter *it)
{
	GtkTreePath *path = gtk_tree_model_get_path(m, it);
	gboolean odd = gtk_tree_path_get_indices(path)[0] & 1;
	gtk_tree_path_free(path);
	return odd;
}

static void cell_text(GtkTreeViewColumn *c, GtkCellRenderer *cell, GtkTreeModel *m, GtkTreeIter *it, gpointer data)
{
	(void)c;
	int v = GPOINTER_TO_INT(data);
	char s[256];
	g_autofree char *str = NULL;
	GdkPixbuf *icon = NULL;
	double d;
	int i;
	guint64 u;
	gint64 l;
	switch (v) {
	case V_NAME:
		gtk_tree_model_get(m, it, C_NAME, &str, C_ICON, &icon, -1);
		g_strlcpy(s, str ? str : "", sizeof s);
		if (icon)
			g_object_unref(icon);           /* the store keeps it */
		break;
	case V_USER:
		gtk_tree_model_get(m, it, C_USER, &str, -1);
		g_strlcpy(s, str ? str : "", sizeof s);
		break;
	case V_CPU:
	case V_ENERGY:
	case V_AVG:
	case V_ALTIVEC:
		gtk_tree_model_get(m, it, VCOLS[v].store_col, &d, -1);
		snprintf(s, sizeof s, "%.1f", d);
		break;
	case V_TIME:
		gtk_tree_model_get(m, it, C_TIME, &d, -1);
		str = format_time(d);
		g_strlcpy(s, str, sizeof s);
		break;
	case V_THREADS:
	case V_PID:
		gtk_tree_model_get(m, it, VCOLS[v].store_col, &i, -1);
		snprintf(s, sizeof s, "%d", i);
		break;
	case V_MEM:
	case V_PRIV:
	case V_SHARED:
		gtk_tree_model_get(m, it, VCOLS[v].store_col, &u, -1);
		str = format_bytes(u);
		g_strlcpy(s, str, sizeof s);
		break;
	default:                                        /* bytes read and written */
		gtk_tree_model_get(m, it, VCOLS[v].store_col, &l, -1);
		if (l < 0) {
			s[0] = 0;
		} else {
			str = format_bytes(l);
			g_strlcpy(s, str, sizeof s);
		}
		break;
	}
	act_cell_set(cell, s, icon, odd_row(m, it));
}

/* A column's heading clicked: sort by it (a number's biggest first, as on the Mac), or
 * the other way if it is already sorted by. */
static void sync_sort_arrows(void)
{
	for (int v = 0; v < N_V; v++) {
		gboolean on = VCOLS[v].store_col == W.sort_col[W.tab];
		gtk_tree_view_column_set_sort_indicator(W.cols[v], on);
		if (on)
			gtk_tree_view_column_set_sort_order(W.cols[v], W.sort_order[W.tab]);
	}
}

static void on_heading(GtkTreeViewColumn *c, gpointer data)
{
	(void)c;
	int col = VCOLS[GPOINTER_TO_INT(data)].store_col;
	if (col == W.sort_col[W.tab]) {
		W.sort_order[W.tab] = W.sort_order[W.tab] == GTK_SORT_ASCENDING ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING;
	} else {
		W.sort_col[W.tab] = col;
		W.sort_order[W.tab] = numeric(col) ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING;
	}
	sync_sort_arrows();
	sync_rows();
	settings_save();
}

/* ---- Views, filters, titles ---- */

static void sync_title(void)
{
	g_autofree char *t = g_strdup_printf("Activity Monitor (%s)", SHOW_TITLES[W.show]);
	gtk_window_set_title(W.win, t);
}

/* The view's columns, in its order (% AltiVec only where there are counters to read). */
static void show_columns(int tab)
{
	W.altivec_shown = sys.have_altivec;
	for (int v = 0; v < N_V; v++)
		gtk_tree_view_column_set_visible(W.cols[v], FALSE);
	GtkTreeViewColumn *prev = NULL;
	for (int i = 0; TAB_COLS[tab][i] >= 0; i++) {
		if (TAB_COLS[tab][i] == V_ALTIVEC && !W.altivec_shown)
			continue;
		GtkTreeViewColumn *c = W.cols[TAB_COLS[tab][i]];
		gtk_tree_view_column_set_visible(c, TRUE);
		gtk_tree_view_move_column_after(GTK_TREE_VIEW(W.tree), c, prev);
		prev = c;
	}
}

static void set_tab(int tab)
{
	W.tab = tab;
	menus_sync();
	show_columns(tab);
	/* A view sorts by what it last sorted by, if that is one of its columns. */
	int col = W.sort_col[tab];
	gboolean shown = col == C_KEY;
	for (int i = 0; TAB_COLS[tab][i] >= 0; i++)
		shown |= VCOLS[TAB_COLS[tab][i]].store_col == col;
	if (!shown) {
		W.sort_col[tab] = col = TAB_SORT[tab];
		W.sort_order[tab] = GTK_SORT_DESCENDING;
	}
	sync_sort_arrows();
	W.syncing = TRUE;
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(W.seg[tab]), TRUE);
	W.syncing = FALSE;
	panels_show(tab);
	if (W.store) {
		int had = act_needs;
		set_needs();
		if (act_needs & ~had)
			procs_read_extras();
		sync_rows();                /* its columns, up to date */
	}
	settings_save();
}

static void set_show(int show)
{
	W.show = show;
	W.show_chosen = TRUE;
	menus_sync();
	sync_title();
	sync_rows();
	settings_save();
}

static void set_interval(int seconds)
{
	W.interval = seconds;
	menus_sync();
	restart_timer();
	settings_save();
}

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)u;
	const char *t = gtk_entry_get_text(GTK_ENTRY(e));
	g_free(W.filter);
	W.filter = t && *t ? g_utf8_casefold(t, -1) : NULL;
	sync_rows();
}

static void on_segment(GtkToggleButton *b, gpointer data)
{
	if (W.syncing || !gtk_toggle_button_get_active(b))
		return;
	set_tab(GPOINTER_TO_INT(data));
}

/* ---- Doing things to the selected process ---- */

static void do_inspect(void)
{
	int pid;
	unsigned long long start;
	if (selected(&pid, &start))
		inspect_open(W.win, pid, start);
}

static void do_quit(void)
{
	int pid;
	unsigned long long start;
	if (selected(&pid, &start))
		quit_ask(W.win, pid, start);
}

static void do_signal(void)
{
	int pid;
	unsigned long long start;
	if (selected(&pid, &start))
		signal_ask(W.win, pid, start);
}

static void on_stop_btn(GtkButton *b, gpointer u) { (void)b; (void)u; do_quit(); }
static void on_info_btn(GtkButton *b, gpointer u) { (void)b; (void)u; do_inspect(); }
static void on_inspect_item(GtkMenuItem *m, gpointer u) { (void)m; (void)u; do_inspect(); }
static void on_quit_item(GtkMenuItem *m, gpointer u) { (void)m; (void)u; do_quit(); }
static void on_signal_item(GtkMenuItem *m, gpointer u) { (void)m; (void)u; do_signal(); }

static void on_show_item(GtkCheckMenuItem *m, gpointer data)
{
	if (gtk_check_menu_item_get_active(m) && GPOINTER_TO_INT(data) != W.show)
		set_show(GPOINTER_TO_INT(data));
}

static void on_interval_item(GtkCheckMenuItem *m, gpointer data)
{
	if (gtk_check_menu_item_get_active(m) && GPOINTER_TO_INT(data) != W.interval)
		set_interval(GPOINTER_TO_INT(data));
}

static void on_row_activated(GtkTreeView *tv, GtkTreePath *path, GtkTreeViewColumn *col, gpointer u)
{
	(void)tv;
	(void)path;
	(void)col;
	(void)u;
	do_inspect();
}

static void on_selection(GtkTreeSelection *s, gpointer u)
{
	(void)u;
	gboolean any = gtk_tree_selection_get_selected(s, NULL, NULL);
	gtk_widget_set_sensitive(W.stop, any);
	gtk_widget_set_sensitive(W.info, any);
	menus_sync();
}

/* ---- The action menu ---- */

static GtkWidget *menu_item(GtkWidget *menu, const char *label, GCallback cb, guint key, GdkModifierType mods, gboolean on)
{
	GtkWidget *mi = gtk_menu_item_new_with_label(label);
	if (key)
		gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(mi))), key, mods);
	if (cb)
		g_signal_connect(mi, "activate", cb, NULL);
	gtk_widget_set_sensitive(mi, on);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	return mi;
}

static void radio_items(GtkWidget *menu, const char *const *labels, const int *values, int n, int current, GCallback cb)
{
	GSList *group = NULL;
	for (int i = 0; i < n; i++) {
		GtkWidget *mi = gtk_radio_menu_item_new_with_label(group, labels[i]);
		group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(mi));
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), values[i] == current);
		g_signal_connect(mi, "toggled", cb, GINT_TO_POINTER(values[i]));
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
	}
}

static gboolean destroy_later(gpointer data)
{
	gtk_widget_destroy(data);
	return G_SOURCE_REMOVE;
}

static void on_menu_gone(GtkMenuShell *m, gpointer u)
{
	(void)u;
	g_idle_add(destroy_later, m);
}

static GtkWidget *action_menu(void)
{
	int pid;
	unsigned long long start;
	gboolean any = selected(&pid, &start);
	GtkWidget *m = gtk_menu_new();
	menu_item(m, "Inspect Process", G_CALLBACK(on_inspect_item), GDK_KEY_i, GDK_CONTROL_MASK, any);
	menu_item(m, "Quit Process…", G_CALLBACK(on_quit_item), GDK_KEY_q, GDK_CONTROL_MASK | GDK_MOD1_MASK, any);
	menu_item(m, "Send Signal to Process…", G_CALLBACK(on_signal_item), 0, 0, any);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	static const int shows[] = {SHOW_MINE, SHOW_ALL, SHOW_OTHERS};
	radio_items(m, SHOW_TITLES, shows, 3, W.show, G_CALLBACK(on_show_item));
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	GtkWidget *upd = menu_item(m, "Update Frequency", NULL, 0, 0, TRUE);
	GtkWidget *sub = gtk_menu_new();
	static const char *ilabels[] = {"Very Often (1 sec)", "Often (2 sec)", "Normally (5 sec)"};
	static const int ivals[] = {1, 2, 5};
	radio_items(sub, ilabels, ivals, 3, W.interval, G_CALLBACK(on_interval_item));
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(upd), sub);
	gtk_widget_show_all(m);
	gtk_menu_attach_to_widget(GTK_MENU(m), GTK_WIDGET(W.win), NULL);
	g_signal_connect(m, "deactivate", G_CALLBACK(on_menu_gone), NULL);
	return m;
}

static void on_gear(GtkButton *b, gpointer u)
{
	(void)u;
	GtkWidget *m = action_menu();
	GdkEvent *e = gtk_get_current_event();
	gtk_menu_popup_at_widget(GTK_MENU(m), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, e);
	if (e)
		gdk_event_free(e);
}

/* A right click on a row: select it, then the menu for it. */
static gboolean on_tree_press(GtkWidget *wd, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != GDK_BUTTON_SECONDARY)
		return FALSE;
	GtkTreePath *path;
	if (!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(wd), (int)e->x, (int)e->y, &path, NULL, NULL, NULL))
		return TRUE;
	gtk_tree_selection_select_path(W.sel, path);
	gtk_tree_path_free(path);
	GtkWidget *m = gtk_menu_new();
	menu_item(m, "Inspect Process", G_CALLBACK(on_inspect_item), GDK_KEY_i, GDK_CONTROL_MASK, TRUE);
	menu_item(m, "Quit Process…", G_CALLBACK(on_quit_item), 0, 0, TRUE);
	menu_item(m, "Send Signal to Process…", G_CALLBACK(on_signal_item), 0, 0, TRUE);
	gtk_widget_show_all(m);
	gtk_menu_attach_to_widget(GTK_MENU(m), GTK_WIDGET(W.win), NULL);
	g_signal_connect(m, "deactivate", G_CALLBACK(on_menu_gone), NULL);
	gtk_menu_popup_at_pointer(GTK_MENU(m), (GdkEvent *)e);
	return TRUE;
}

/* ---- Keys ---- */

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, gpointer u)
{
	(void)wd;
	(void)u;
	guint key = gdk_keyval_to_lower(e->keyval);
	gboolean cmd = (e->state & CMD_MASK) != 0, alt = (e->state & GDK_MOD1_MASK) != 0;
	if (key == GDK_KEY_Escape && gtk_widget_has_focus(W.search)) {
		gtk_entry_set_text(GTK_ENTRY(W.search), "");
		gtk_widget_grab_focus(W.tree);
		return TRUE;
	}
	if (!cmd)
		return FALSE;
	if (key == GDK_KEY_f) {
		gtk_widget_grab_focus(W.search);
	} else if (key == GDK_KEY_i) {
		do_inspect();
	} else if (key == GDK_KEY_q && alt) {
		do_quit();
	} else if (key == GDK_KEY_q) {
		g_application_quit(G_APPLICATION(act_app));
	} else if (key == GDK_KEY_w) {
		gtk_widget_destroy(GTK_WIDGET(W.win));
	} else if (key >= GDK_KEY_1 && key <= GDK_KEY_5) {
		set_tab(key - GDK_KEY_1);
	} else {
		return FALSE;
	}
	return TRUE;
}

/* ---- Hidden or shown ---- */

static gboolean on_state(GtkWidget *wd, GdkEventWindowState *e, gpointer u)
{
	(void)wd;
	(void)u;
	gboolean was = W.hidden;
	W.hidden = (e->new_window_state & GDK_WINDOW_STATE_ICONIFIED) != 0;
	if (W.hidden)
		altivec_stop();
	else
		altivec_start();
	if (was && !W.hidden)
		sync_rows();
	return FALSE;
}

static gboolean on_map(GtkWidget *wd, GdkEvent *e, gpointer u)
{
	(void)wd;
	(void)e;
	(void)u;
	W.hidden = FALSE;
	altivec_start();
	sync_rows();
	return FALSE;
}

static gboolean on_unmap(GtkWidget *wd, GdkEvent *e, gpointer u)
{
	(void)wd;
	(void)e;
	(void)u;
	W.hidden = TRUE;
	altivec_stop();
	return FALSE;
}

static void on_size(GtkWidget *wd, GdkRectangle *r, gpointer u)
{
	(void)r;
	(void)u;
	gtk_window_get_size(GTK_WINDOW(wd), &W.width, &W.height);
}

static void on_destroy(GtkWidget *wd, gpointer u)
{
	(void)wd;
	(void)u;
	settings_save();
	altivec_stop();
	if (W.timer)
		g_source_remove(W.timer);
	if (W.first_timer)
		g_source_remove(W.first_timer);
	W.timer = W.first_timer = 0;
	/* Forget the rows (the processes stay known). */
	if (W.slots) {
		for (guint i = 0; i < W.slots->len; i++)
			g_free(W.slots->pdata[i]);
		g_ptr_array_set_size(W.slots, 0);
	}
	g_clear_object(&W.store);
	W.win = NULL;
}

/* ---- The toolbar's glyphs ---- */

enum { GLYPH_STOP, GLYPH_INFO, GLYPH_GEAR, GLYPH_CHEVRON };

static gboolean draw_glyph(GtkWidget *wd, cairo_t *cr, gpointer data)
{
	int kind = GPOINTER_TO_INT(data);
	double w = gtk_widget_get_allocated_width(wd), h = gtk_widget_get_allocated_height(wd), s = MIN(w, h);
	GtkWidget *b = gtk_widget_get_ancestor(wd, GTK_TYPE_BUTTON);
	double a = b && !gtk_widget_is_sensitive(b) ? .3 : 1;
	cairo_translate(cr, (w - s) / 2, (h - s) / 2);
	cairo_scale(cr, s, s);
	/* the theme's grey for words, and the button's own colour for what's cut out of it */
	GtkStyleContext *sc = gtk_widget_get_style_context(wd);
	GdkRGBA ink = {.33, .33, .35, 1}, hole = {1, 1, 1, 1};
	gtk_style_context_lookup_color(sc, "g4_text_secondary", &ink);
	gtk_style_context_lookup_color(sc, "g4_control", &hole);
	cairo_set_source_rgba(cr, ink.red, ink.green, ink.blue, a);
	switch (kind) {
	case GLYPH_STOP:
	case GLYPH_INFO:
		cairo_arc(cr, .5, .5, .47, 0, 2 * G_PI);
		cairo_fill(cr);
		gdk_cairo_set_source_rgba(cr, &hole);
		if (kind == GLYPH_STOP) {
			cairo_set_line_width(cr, .12);
			cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
			cairo_move_to(cr, .33, .33);
			cairo_line_to(cr, .67, .67);
			cairo_move_to(cr, .67, .33);
			cairo_line_to(cr, .33, .67);
			cairo_stroke(cr);
		} else {
			cairo_arc(cr, .5, .27, .08, 0, 2 * G_PI);
			cairo_fill(cr);
			cairo_rectangle(cr, .43, .41, .14, .35);
			cairo_fill(cr);
		}
		break;
	case GLYPH_GEAR:
		cairo_push_group(cr);
		cairo_set_source_rgba(cr, ink.red, ink.green, ink.blue, a);
		cairo_arc(cr, .5, .5, .33, 0, 2 * G_PI);
		cairo_fill(cr);
		for (int i = 0; i < 8; i++) {
			cairo_save(cr);
			cairo_translate(cr, .5, .5);
			cairo_rotate(cr, i * G_PI / 4);
			cairo_rectangle(cr, -.085, -.49, .17, .2);
			cairo_fill(cr);
			cairo_restore(cr);
		}
		cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
		cairo_arc(cr, .5, .5, .14, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_pop_group_to_source(cr);
		cairo_paint(cr);
		break;
	case GLYPH_CHEVRON:
		cairo_set_line_width(cr, .13);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
		cairo_move_to(cr, .2, .42);
		cairo_line_to(cr, .5, .66);
		cairo_line_to(cr, .8, .42);
		cairo_stroke(cr);
		break;
	}
	return TRUE;
}

static GtkWidget *glyph(int kind, int size)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, size, size);
	g_signal_connect(d, "draw", G_CALLBACK(draw_glyph), GINT_TO_POINTER(kind));
	return d;
}

static GtkWidget *tool_button(int kind, const char *tip)
{
	GtkWidget *b = gtk_button_new();
	act_add_class(b, "tool");
	if (kind == GLYPH_GEAR) {
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
		gtk_box_pack_start(GTK_BOX(box), glyph(GLYPH_GEAR, 16), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), glyph(GLYPH_CHEVRON, 9), FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(b), box);
	} else {
		gtk_container_add(GTK_CONTAINER(b), glyph(kind, 16));
	}
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	return b;
}

/* ---- Building the window ---- */

static GtkTreeViewColumn *table_column(int v)
{
	GtkTreeViewColumn *c = gtk_tree_view_column_new();
	gtk_tree_view_column_set_title(c, VCOLS[v].title);
	gtk_tree_view_column_set_sizing(c, GTK_TREE_VIEW_COLUMN_FIXED);
	gtk_tree_view_column_set_fixed_width(c, VCOLS[v].width);
	gtk_tree_view_column_set_resizable(c, TRUE);
	gtk_tree_view_column_set_clickable(c, TRUE);
	g_signal_connect(c, "clicked", G_CALLBACK(on_heading), GINT_TO_POINTER(v));
	gtk_tree_view_column_set_alignment(c, 0.5);
	if (v == V_NAME)
		gtk_tree_view_column_set_expand(c, TRUE);
	GtkCellRenderer *tr = act_cell_new(W.tree, v == V_NAME || v == V_USER ? 0 : 1, v == V_NAME, v == V_NAME || v == V_USER);
	gtk_tree_view_column_pack_start(c, tr, TRUE);
	gtk_tree_view_column_set_cell_data_func(c, tr, cell_text, GINT_TO_POINTER(v), NULL);
	return c;
}

static GtkWidget *toolbar(void)
{
	GtkWidget *tb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	act_add_class(tb, "toolbar");
	W.stop = tool_button(GLYPH_STOP, "Quit the selected process (Ctrl-Alt-Q)");
	W.info = tool_button(GLYPH_INFO, "Inspect the selected process (Ctrl-I)");
	W.gear = tool_button(GLYPH_GEAR, "Inspect, quit or signal a process; which processes to show");
	g_signal_connect(W.stop, "clicked", G_CALLBACK(on_stop_btn), NULL);
	g_signal_connect(W.info, "clicked", G_CALLBACK(on_info_btn), NULL);
	g_signal_connect(W.gear, "clicked", G_CALLBACK(on_gear), NULL);
	gtk_box_pack_start(GTK_BOX(tb), W.stop, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), W.info, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(tb), W.gear, FALSE, FALSE, 0);

	GtkWidget *seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	act_add_class(seg, "segments");
	act_add_class(seg, "linked");
	gtk_widget_set_valign(seg, GTK_ALIGN_CENTER);
	GSList *group = NULL;
	for (int t = 0; t < N_TABS; t++) {
		W.seg[t] = gtk_radio_button_new_with_label(group, TAB_NAMES[t]);
		group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(W.seg[t]));
		gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(W.seg[t]), FALSE);
		gtk_widget_set_focus_on_click(W.seg[t], FALSE);
		g_autofree char *tip = g_strdup_printf("%s (Ctrl-%d)", TAB_NAMES[t], t + 1);
		gtk_widget_set_tooltip_text(W.seg[t], tip);
		g_signal_connect(W.seg[t], "toggled", G_CALLBACK(on_segment), GINT_TO_POINTER(t));
		gtk_box_pack_start(GTK_BOX(seg), W.seg[t], FALSE, FALSE, 0);
	}
	gtk_box_set_center_widget(GTK_BOX(tb), seg);

	W.search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(W.search), "Search");
	gtk_entry_set_width_chars(GTK_ENTRY(W.search), 20);
	gtk_widget_set_valign(W.search, GTK_ALIGN_CENTER);
	g_signal_connect(W.search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_end(GTK_BOX(tb), W.search, FALSE, FALSE, 0);
	return tb;
}

/* ---- The menu bar's menus (g4menu.h): each item an action of Activity Monitor's ---- */

static void a_close(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_destroy(GTK_WIDGET(W.win)); }
static void a_quit(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; g_application_quit(G_APPLICATION(act_app)); }
static void a_find(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(W.search); }
static void a_inspect(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; do_inspect(); }
static void a_quit_process(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; do_quit(); }
static void a_signal(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; do_signal(); }
static void a_tab(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)u; int t = g_variant_get_int32(v); if (t >= 0 && t < N_TABS) set_tab(t); }
static void a_show(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)u; int s = g_variant_get_int32(v); if (s >= SHOW_MINE && s <= SHOW_OTHERS && s != W.show) set_show(s); }
static void a_interval(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)u; int i = g_variant_get_int32(v); if (i > 0 && i != W.interval) set_interval(i); }

static const GActionEntry actions[] = {
	{"close", a_close, NULL, NULL, NULL, {0}}, {"quit", a_quit, NULL, NULL, NULL, {0}},
	{"find", a_find, NULL, NULL, NULL, {0}}, {"inspect", a_inspect, NULL, NULL, NULL, {0}},
	{"quit-process", a_quit_process, NULL, NULL, NULL, {0}}, {"send-signal", a_signal, NULL, NULL, NULL, {0}},
	{"tab", NULL, "i", "0", a_tab, {0}}, {"show", NULL, "i", "1", a_show, {0}},
	{"interval", NULL, "i", "5", a_interval, {0}},
};

static const G4Menu menu[] = {
	{"Activity Monitor", NULL, NULL},
	{"Hide Activity Monitor", "app.hide", "<Primary>h"}, {"-", NULL, NULL},
	{"Quit Activity Monitor", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"Close", "app.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL}, {"Find", "app.find", "<Primary>f"},
	{"View", NULL, NULL},
	{"CPU", "app.tab(0)", "<Primary>1"}, {"Memory", "app.tab(1)", "<Primary>2"}, {"Energy", "app.tab(2)", "<Primary>3"},
	{"Disk", "app.tab(3)", "<Primary>4"}, {"Network", "app.tab(4)", "<Primary>5"}, {"-", NULL, NULL},
	{"My Processes", "app.show(0)", NULL}, {"All Processes", "app.show(1)", NULL},
	{"Other Users' Processes", "app.show(2)", NULL}, {"-", NULL, NULL},
	{"{Update Frequency", NULL, NULL},
	{"Very Often (1 sec)", "app.interval(1)", NULL}, {"Often (2 sec)", "app.interval(2)", NULL},
	{"Normally (5 sec)", "app.interval(5)", NULL},
	{"}", NULL, NULL},
	{"-", NULL, NULL}, {"Inspect Process", "app.inspect", "<Primary>i"},
	{"Quit Process…", "app.quit-process", "<Primary><Alt>q"}, {"Send Signal to Process…", "app.send-signal", NULL},
};

/* The menus' ticks, and what a process chosen allows */
static void menus_sync(void)
{
	GActionMap *m = G_ACTION_MAP(act_app);
	GAction *a;
	if ((a = g_action_map_lookup_action(m, "tab")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(W.tab));
	if ((a = g_action_map_lookup_action(m, "show")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(W.show));
	if ((a = g_action_map_lookup_action(m, "interval")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_int32(W.interval));
	gboolean any = W.sel && gtk_tree_selection_get_selected(W.sel, NULL, NULL);
	static const char *const need[] = {"inspect", "quit-process", "send-signal"};
	for (guint i = 0; i < G_N_ELEMENTS(need); i++)
		if ((a = g_action_map_lookup_action(m, need[i])))
			g_simple_action_set_enabled(G_SIMPLE_ACTION(a), any);
}

static void menus_install(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_action_map_add_action_entries(G_ACTION_MAP(act_app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(act_app, menu, G_N_ELEMENTS(menu));
	menus_sync();
}

static void build(void)
{
	W.me = getuid();
	menus_install();
	GtkWidget *win = gtk_application_window_new(act_app);
	W.win = GTK_WINDOW(win);
	act_add_class(win, "g4-activity");
	gtk_window_set_icon_name(W.win, "g4-activity");
	GdkRectangle wa = {0, 0, 1024, 740};
	GdkMonitor *mon = gdk_display_get_primary_monitor(gtk_widget_get_display(win));
	if (!mon)
		mon = gdk_display_get_monitor(gtk_widget_get_display(win), 0);
	if (mon)
		gdk_monitor_get_workarea(mon, &wa);
	/* Clear of the Dock along the bottom of a 1024 x 768 screen. */
	int dw = MIN(900, wa.width * 88 / 100), dh = MIN(640, wa.height * 82 / 100);
	if (W.width >= 640 && W.height >= 400)
		dw = MIN(W.width, wa.width), dh = MIN(W.height, wa.height);
	gtk_window_set_default_size(W.win, dw, dh);
	g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(win, "window-state-event", G_CALLBACK(on_state), NULL);
	g_signal_connect(win, "map-event", G_CALLBACK(on_map), NULL);
	g_signal_connect(win, "unmap-event", G_CALLBACK(on_unmap), NULL);
	g_signal_connect(win, "size-allocate", G_CALLBACK(on_size), NULL);

	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), v);
	gtk_box_pack_start(GTK_BOX(v), toolbar(), FALSE, FALSE, 0);

	W.store = gtk_list_store_new(N_C, G_TYPE_INT, G_TYPE_UINT64, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_STRING,
				     G_TYPE_STRING, G_TYPE_DOUBLE, G_TYPE_DOUBLE, G_TYPE_INT, G_TYPE_UINT64, G_TYPE_UINT64,
				     G_TYPE_UINT64, G_TYPE_DOUBLE, G_TYPE_DOUBLE, G_TYPE_INT64, G_TYPE_INT64, G_TYPE_DOUBLE);
	if (!W.slots)
		W.slots = g_ptr_array_new();
	W.tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(W.store));
	act_add_class(W.tree, "processes");
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(W.tree), FALSE);
	for (int c = 0; c < N_V; c++) {
		W.cols[c] = table_column(c);
		gtk_tree_view_append_column(GTK_TREE_VIEW(W.tree), W.cols[c]);
	}
	gtk_tree_view_set_fixed_height_mode(GTK_TREE_VIEW(W.tree), TRUE);
	W.sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(W.tree));
	g_signal_connect(W.sel, "changed", G_CALLBACK(on_selection), NULL);
	g_signal_connect(W.tree, "row-activated", G_CALLBACK(on_row_activated), NULL);
	g_signal_connect(W.tree, "button-press-event", G_CALLBACK(on_tree_press), NULL);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(sw), W.tree);
	gtk_box_pack_start(GTK_BOX(v), sw, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(v), panels_new(), FALSE, FALSE, 0);

	gtk_widget_show_all(v);
	sync_title();
	set_tab(W.tab);
	gtk_widget_set_sensitive(W.stop, FALSE);
	gtk_widget_set_sensitive(W.info, FALSE);
	gtk_widget_grab_focus(W.tree);
}

/* For tests (G4_ACTIVITY_DEBUG=1): SIGUSR1 prints the view, its sort and its first
 * rows, so sorting and searching can be checked without reading a screenshot. */
static gboolean on_dump(gpointer u)
{
	(void)u;
	if (!W.store)
		return G_SOURCE_CONTINUE;
	int col = W.sort_col[W.tab];
	GtkSortType order = W.sort_order[W.tab];
	int rows = gtk_tree_model_iter_n_children(GTK_TREE_MODEL(W.store), NULL);
	printf("view=%s show=%s sort=%d %s rows=%d filter=%s title=%s\n", TAB_NAMES[W.tab], SHOW_TITLES[W.show], col,
	       order == GTK_SORT_ASCENDING ? "ascending" : "descending", rows, W.filter ? W.filter : "",
	       gtk_window_get_title(W.win));
	printf("altivec: %s %.1f%% of the processor, %.1f%% of instructions, %.0f a second%s%s\n",
	       sys.have_altivec ? sys.altivec_own ? "counting (own processes)" : "counting" : "none", sys.altivec,
	       sys.altivec_share, sys.altivec_rate,
	       sys.altivec_why[0] ? "; " : "", sys.altivec_why);
	GtkTreeIter it;
	gboolean ok = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(W.store), &it);
	for (int i = 0; ok && i < 8; i++, ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(W.store), &it)) {
		g_autofree char *name = NULL, *user = NULL;
		int pid, threads;
		double cpu, time, energy, avg, altivec;
		guint64 mem, priv, shared;
		gint64 rd, wr;
		gtk_tree_model_get(GTK_TREE_MODEL(W.store), &it, C_NAME, &name, C_USER, &user, C_PID, &pid, C_THREADS, &threads,
				   C_CPU, &cpu, C_TIME, &time, C_ENERGY, &energy, C_AVG, &avg, C_MEM, &mem, C_PRIV, &priv,
				   C_SHARED, &shared, C_READ, &rd, C_WRITTEN, &wr, C_ALTIVEC, &altivec, -1);
		printf("  %-22s pid=%-8d user=%-12s cpu=%5.1f time=%8.2f thr=%3d mem=%" G_GUINT64_FORMAT " priv=%" G_GUINT64_FORMAT
		       " shared=%" G_GUINT64_FORMAT " energy=%.1f avg=%.1f read=%" G_GINT64_FORMAT " written=%" G_GINT64_FORMAT
		       " altivec=%.1f\n",
		       name, pid, user, cpu, time, threads, mem, priv, shared, energy, avg, rd, wr, altivec);
	}
	fflush(stdout);
	return G_SOURCE_CONTINUE;
}

void act_present(void)
{
	if (!W.win) {
		build();
		sync_rows();
		panels_update();
		restart_timer();
		W.first_timer = g_timeout_add(700, on_first, NULL);
		if (g_getenv("G4_ACTIVITY_DEBUG")) {
			g_unix_signal_add(SIGUSR1, on_dump, NULL);
			g_signal_connect(W.win, "draw", G_CALLBACK(on_draw_start), NULL);
			g_signal_connect_after(W.win, "draw", G_CALLBACK(on_draw_end), NULL);
		}
	}
	gtk_window_present(W.win);
}

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win. */
static void g4_colour_fallback(void)
{
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

/* ---- Look ---- */

/* (in the theme's colours, g4_*: Light and Dark both) */
static const char CSS[] =
	"window.g4-activity { background: @g4_window; }"
	".g4-activity label, .g4-activity button, .g4-activity entry, .g4-activity treeview { font-family: Inter; color: @g4_text; }"
	".g4-activity .toolbar { background-image: linear-gradient(@g4_toolbar_top, @g4_toolbar_bottom); border-bottom: 1px solid @g4_toolbar_line; padding: 7px 12px 8px; }"
	".g4-activity .toolbar button.tool { min-height: 24px; min-width: 32px; padding: 0 8px; border-radius: 5px; border: 1px solid @g4_border;"
	"  background-image: linear-gradient(@g4_control, shade(@g4_control, 0.96)); box-shadow: 0 1px @g4_shadow; outline: none; }"
	".g4-activity .toolbar button.tool:hover { background-image: linear-gradient(@g4_control_hover, shade(@g4_control_hover, 0.96)); }"
	".g4-activity .toolbar button.tool:active { background-image: linear-gradient(@g4_control_active, shade(@g4_control_active, 1.03)); }"
	".g4-activity .toolbar button.tool:disabled { background-image: linear-gradient(@g4_control_disabled, @g4_control_disabled); border-color: @g4_separator; }"
	".g4-activity .segments button { min-height: 24px; padding: 0 14px; border-radius: 0; border: 1px solid @g4_border; border-left-width: 0;"
	"  background-image: linear-gradient(@g4_control, shade(@g4_control, 0.96)); box-shadow: 0 1px @g4_shadow; outline: none; }"
	".g4-activity .segments button label { font-size: 13.5px; color: @g4_text; }"
	".g4-activity .segments button:first-child { border-left-width: 1px; border-radius: 5px 0 0 5px; }"
	".g4-activity .segments button:last-child { border-radius: 0 5px 5px 0; }"
	".g4-activity .segments button:hover { background-image: linear-gradient(@g4_control_hover, shade(@g4_control_hover, 0.96)); }"
	".g4-activity .segments button:checked { background-image: none; background-color: mix(@g4_text_secondary, @g4_window, 0.25); border-color: @g4_border; box-shadow: none; }"
	".g4-activity .segments button:checked label { color: #ffffff; }"
	".g4-activity .toolbar entry { min-height: 24px; border-radius: 6px; border: 1px solid @g4_border; background: @g4_content; font-size: 13px; }"
	".g4-activity .toolbar entry image { color: @g4_text_secondary; }"
	".g4-activity treeview.processes { font-size: 12.5px; }"
	".g4-activity treeview.processes header button { font-size: 12.5px; font-weight: normal; color: @g4_text; background: @g4_content;"
	"  border-bottom: 1px solid @g4_separator; border-right: 1px solid @g4_separator; padding: 3px 4px; }"
	/* GTK draws the arrow up for biggest first: the Mac draws it down. */
	".g4-activity treeview.processes header button image { -gtk-icon-transform: rotate(180deg); }"
	".g4-activity treeview.processes:selected { background-color: @g4_accent; color: #ffffff; }"
	".g4-activity .under-table { background: @g4_window; border-top: 1px solid @g4_separator; padding: 12px 12px 13px; }"
	".g4-activity .panel { background: @g4_content; border: 1px solid @g4_border; border-radius: 4px; min-height: 100px; }"
	".g4-activity .panel .col { padding: 5px 12px 4px; }"
	".g4-activity .panel .row { border-bottom: 1px solid @g4_separator; padding: 2px 0 2px; min-height: 18px; }"
	".g4-activity .panel .row.last { border-bottom: none; }"
	".g4-activity .panel label { font-size: 13px; }"
	".g4-activity .panel .divider { background: @g4_separator; min-width: 1px; }"
	".g4-activity .panel .graph-box { padding: 5px 12px 6px; }"
	".g4-activity .panel .graph-title { font-size: 10.5px; font-weight: 600; color: @g4_text_secondary; border-bottom: 1px solid @g4_separator; padding-bottom: 3px; }"
	".g4-activity .panel .red { color: #e0443a; }"
	".g4-activity .panel .blue { color: #3b9de8; }"
	".g4-activity .panel .green { color: #3fae4a; }"
	".g4-activity .panel .dim { color: @g4_text_secondary; }"
	".g4-activity-dialog { background: @g4_window; }"
	".g4-activity-dialog label { font-family: Inter; font-size: 13px; color: @g4_text; }"
	".g4-activity-dialog .title { font-weight: 700; }"
	".g4-activity-dialog button { min-width: 74px; }"
	".g4-inspect { background: @g4_window; }"
	".g4-inspect label { font-family: Inter; font-size: 12.5px; }"
	".g4-inspect .name { font-size: 15px; font-weight: 600; }"
	".g4-inspect .key { color: @g4_text_secondary; }"
	".g4-inspect textview, .g4-inspect textview text { font-family: 'JetBrains Mono', monospace; font-size: 11px; }"
	".g4-inspect notebook > stack { padding: 10px; }"
	".g4-inspect .note { color: @g4_text_secondary; }"
	".g4-inspect button.link { padding: 0; min-height: 0; border: none; background: none; box-shadow: none; color: @g4_link; }";

void act_startup(void)
{
	settings_load();
	procs_init();
	procs_gone = on_gone;
	sys_init();
	procs_sample();
	sys_sample(0);
	g4_colour_fallback();
	W.css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(W.css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(W.css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}
