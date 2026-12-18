/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Inspect window: one process in detail, as the Mac's has it. At the top, its
 * name, parent, user and share of the processor; then its memory (with the map of what
 * it has loaded), statistics, open files and network connections, and environment.
 * /proc shows another person's process only in part: what it won't show is said to be
 * not permitted. The numbers follow each sample; the longer lists are read again only
 * when their tab is opened, and then every few samples while it is on show. */
#include "activity.h"

#include <errno.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { T_MEMORY, T_STATS, T_FILES, T_ENV };

typedef struct {
	int pid;
	unsigned long long start;
	char *name;
	GtkWidget *win, *notebook, *parent_btn, *user, *cpu, *state, *quit;
	GtkWidget *mem[6], *stat[10];
	GtkTextBuffer *maps, *files, *env;
	gboolean gone;
	int since[4];               /* samples since each list was read */
} Insp;

static GList *open_list;

/* ---- Reading ---- */

static char *read_whole(int pid, const char *what, gsize *len, int *err)
{
	g_autofree char *path = g_strdup_printf("/proc/%d/%s", pid, what);
	char *s = NULL;
	GError *e = NULL;
	*err = 0;
	if (!g_file_get_contents(path, &s, len, &e)) {
		*err = e && e->code == G_FILE_ERROR_ACCES ? EACCES : ENOENT;
		g_clear_error(&e);
		return NULL;
	}
	return s;
}

static long status_kb(const char *status, const char *key)
{
	const char *l = status ? strstr(status, key) : NULL;
	return l ? strtol(l + strlen(key), NULL, 10) : -1;
}

static char *kb_text(long kb)
{
	return kb < 0 ? g_strdup("Not permitted") : format_bytes(kb * 1024.0);
}

static void set_label(GtkWidget *l, const char *s)
{
	if (strcmp(gtk_label_get_text(GTK_LABEL(l)), s))
		gtk_label_set_text(GTK_LABEL(l), s);
}

/* A list's text, or a note in its place (wrapped, as lists aren't). */
static void set_text(GtkTextBuffer *b, const char *text, gboolean note)
{
	GtkTextView *tv = g_object_get_data(G_OBJECT(b), "view");
	if (tv)
		gtk_text_view_set_wrap_mode(tv, note ? GTK_WRAP_WORD : GTK_WRAP_NONE);
	gtk_text_buffer_set_text(b, text, -1);
}

static void not_permitted(GtkTextBuffer *b, int err)
{
	set_text(b, err == EACCES
		? "Not permitted: this process belongs to someone else, and Linux shows this only to them and to administrators."
		: "The process has quit.", TRUE);
}

/* /proc/net's sockets, by inode: "TCP 127.0.0.1:631 (listening)". */
static void sockets_from(GHashTable *into, const char *file, const char *proto, gboolean v6)
{
	g_autofree char *s = NULL;
	if (!g_file_get_contents(file, &s, NULL, NULL))
		return;
	char **lines = g_strsplit(s, "\n", -1);
	for (int i = 1; lines[i]; i++) {
		char local[80], remote[80];
		unsigned st;
		unsigned long inode;
		if (sscanf(lines[i], " %*d: %79s %79s %x %*s %*s %*s %*s %*s %lu", local, remote, &st, &inode) != 4 || !inode)
			continue;
		char *colon = strrchr(local, ':');
		if (!colon)
			continue;
		unsigned port = (unsigned)strtoul(colon + 1, NULL, 16);
		*colon = 0;
		char addr[64];
		if (!v6) {
			unsigned a = (unsigned)strtoul(local, NULL, 16);  /* in the kernel's order: little end first here */
			unsigned char *b = (unsigned char *)&a;
			if (G_BYTE_ORDER == G_LITTLE_ENDIAN)
				snprintf(addr, sizeof addr, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
			else
				snprintf(addr, sizeof addr, "%u.%u.%u.%u", b[3], b[2], b[1], b[0]);
		} else {
			g_strlcpy(addr, strspn(local, "0") == strlen(local) ? "[::]" : "[IPv6]", sizeof addr);
		}
		const char *what = !strcmp(proto, "TCP") ? (st == 0x0A ? " (listening)" : st == 0x01 ? " (connected)" : "") : "";
		g_hash_table_insert(into, g_strdup_printf("%lu", inode), g_strdup_printf("%s %s:%u%s", proto, addr, port, what));
	}
	g_strfreev(lines);
}

static gint by_number(gconstpointer a, gconstpointer b)
{
	return *(const int *)a - *(const int *)b;
}

static void read_files(Insp *in)
{
	g_autofree char *dir = g_strdup_printf("/proc/%d/fd", in->pid);
	GError *e = NULL;
	GDir *d = g_dir_open(dir, 0, &e);
	if (!d) {
		not_permitted(in->files, e && g_error_matches(e, G_FILE_ERROR, G_FILE_ERROR_ACCES) ? EACCES : ENOENT);
		g_clear_error(&e);
		return;
	}
	GHashTable *socks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	sockets_from(socks, "/proc/net/tcp", "TCP", FALSE);
	sockets_from(socks, "/proc/net/tcp6", "TCP", TRUE);
	sockets_from(socks, "/proc/net/udp", "UDP", FALSE);
	sockets_from(socks, "/proc/net/udp6", "UDP", TRUE);
	GArray *fds = g_array_new(FALSE, FALSE, sizeof(int));
	for (const char *n; (n = g_dir_read_name(d));) {
		int fd = atoi(n);
		g_array_append_val(fds, fd);
	}
	g_dir_close(d);
	g_array_sort(fds, by_number);
	GString *out = g_string_new("");
	for (guint i = 0; i < fds->len; i++) {
		int fd = g_array_index(fds, int, i);
		g_autofree char *link = g_strdup_printf("%s/%d", dir, fd);
		g_autofree char *to = g_file_read_link(link, NULL);
		if (!to)
			continue;
		const char *shown = to;
		g_autofree char *sock = NULL;
		if (g_str_has_prefix(to, "socket:[")) {
			g_autofree char *inode = g_strndup(to + 8, strcspn(to + 8, "]"));
			const char *s = g_hash_table_lookup(socks, inode);
			sock = s ? g_strdup(s) : g_strdup_printf("Socket (local, %s)", inode);
			shown = sock;
		} else if (g_str_has_prefix(to, "pipe:[")) {
			shown = "Pipe";
		} else if (g_str_has_prefix(to, "anon_inode:")) {
			shown = to + 11;
		}
		g_string_append_printf(out, "%4d  %s\n", fd, shown);
	}
	set_text(in->files, out->len ? out->str : "No open files.", !out->len);
	g_string_free(out, TRUE);
	g_array_unref(fds);
	g_hash_table_unref(socks);
}

static void read_env(Insp *in)
{
	gsize len;
	int err;
	g_autofree char *s = read_whole(in->pid, "environ", &len, &err);
	if (!s) {
		not_permitted(in->env, err);
		return;
	}
	if (!len) {
		set_text(in->env, "No environment (or not permitted).", TRUE);
		return;
	}
	for (gsize i = 0; i + 1 < len; i++)
		if (!s[i])
			s[i] = '\n';
	g_autofree char *text = g_utf8_make_valid(s, len);
	set_text(in->env, text, FALSE);
}

static void read_maps(Insp *in)
{
	gsize len;
	int err;
	g_autofree char *s = read_whole(in->pid, "maps", &len, &err);
	if (!s) {
		not_permitted(in->maps, err);
		return;
	}
	g_autofree char *text = g_utf8_make_valid(s, len);
	set_text(in->maps, len ? text : "Not permitted.", !len);
}

/* ---- Filling in ---- */

static void fill(Insp *in)
{
	Proc *p = procs_find(in->pid, in->start);
	if (!p || !proc_alive(in->pid, in->start)) {
		if (!in->gone) {
			in->gone = TRUE;
			g_autofree char *t = g_strdup_printf("%s (%d) has quit", in->name, in->pid);
			gtk_window_set_title(GTK_WINDOW(in->win), t);
			set_label(in->state, "Quit");
			gtk_widget_set_sensitive(in->quit, FALSE);
		}
		return;
	}
	Proc *parent = procs_table() ? g_hash_table_lookup(procs_table(), GINT_TO_POINTER(p->ppid)) : NULL;
	g_autofree char *pt = parent && parent->name ? g_strdup_printf("%s (%d)", parent->name, p->ppid)
						     : g_strdup_printf("%d", p->ppid);
	if (strcmp(gtk_button_get_label(GTK_BUTTON(in->parent_btn)), pt))
		gtk_button_set_label(GTK_BUTTON(in->parent_btn), pt);
	gtk_widget_set_sensitive(in->parent_btn, parent && !parent->kthread && p->ppid > 0);
	g_autofree char *user = g_strdup_printf("%s (%u)", p->user, (unsigned)p->uid);
	set_label(in->user, user);
	g_autofree char *cpu = g_strdup_printf("%.1f", p->cpu);
	set_label(in->cpu, cpu);
	static const char *states[][2] = {{"R", "Running"}, {"S", "Sleeping"}, {"D", "Waiting for the disk"},
					  {"T", "Stopped"}, {"t", "Being traced"}, {"I", "Idle"}};
	const char *st = "Unknown";
	for (guint i = 0; i < G_N_ELEMENTS(states); i++)
		if (p->state == states[i][0][0])
			st = states[i][1];
	set_label(in->state, st);

	int page = gtk_notebook_get_current_page(GTK_NOTEBOOK(in->notebook));
	gsize len;
	int err;
	if (page == T_MEMORY) {
		g_autofree char *status = read_whole(in->pid, "status", &len, &err);
		g_autofree char *roll = read_whole(in->pid, "smaps_rollup", &len, &err);
		g_autofree char *rss = format_bytes(p->rss), *priv = format_bytes(p->rss - p->shared), *shared = format_bytes(p->shared);
		g_autofree char *virt = format_bytes(p->vsize);
		g_autofree char *pss = kb_text(roll ? status_kb(roll, "\nPss:") : -1);
		g_autofree char *swap = kb_text(status ? status_kb(status, "\nVmSwap:") : -1);
		set_label(in->mem[0], rss);
		set_label(in->mem[1], priv);
		set_label(in->mem[2], shared);
		set_label(in->mem[3], pss);
		set_label(in->mem[4], virt);
		set_label(in->mem[5], swap);
		if (in->since[T_MEMORY]++ % 5 == 0)
			read_maps(in);
	} else if (page == T_STATS) {
		g_autofree char *status = read_whole(in->pid, "status", &len, &err);
		g_autofree char *io = read_whole(in->pid, "io", &len, &err);
		char s[10][96];
		snprintf(s[0], sizeof s[0], "%d", p->threads);
		g_autofree char *t = format_time(p->ticks / (double)proc_hz);
		snprintf(s[1], sizeof s[1], "%s", t);
		long vol = status ? status_kb(status, "\nvoluntary_ctxt_switches:") : -1;
		long inv = status ? status_kb(status, "\nnonvoluntary_ctxt_switches:") : -1;
		if (vol >= 0)
			snprintf(s[2], sizeof s[2], "%ld (%ld when it had to wait its turn)", vol + inv, inv);
		else
			snprintf(s[2], sizeof s[2], "Not permitted");
		snprintf(s[3], sizeof s[3], "%lu (%lu from the disk)", p->minflt + p->majflt, p->majflt);
		if (io) {
			long rd = status_kb(io, "\nread_bytes:"), wr = status_kb(io, "\nwrite_bytes:");
			long cr = status_kb(io, "\nsyscr:"), cw = status_kb(io, "\nsyscw:");
			g_autofree char *rb = format_bytes(rd), *wb = format_bytes(wr);
			snprintf(s[4], sizeof s[4], "%s (%ld reads)", rb, cr);
			snprintf(s[5], sizeof s[5], "%s (%ld writes)", wb, cw);
		} else {
			snprintf(s[4], sizeof s[4], "Not permitted");
			snprintf(s[5], sizeof s[5], "Not permitted");
		}
		snprintf(s[6], sizeof s[6], "%ld", p->nice);
		snprintf(s[7], sizeof s[7], "%ld", p->priority);
		/* When it started: boot time plus its start, in clock ticks. */
		static long long btime;
		if (!btime) {
			g_autofree char *stat = NULL;
			if (g_file_get_contents("/proc/stat", &stat, NULL, NULL) && strstr(stat, "\nbtime "))
				btime = g_ascii_strtoll(strstr(stat, "\nbtime ") + 7, NULL, 10);
		}
		g_autoptr(GDateTime) when = g_date_time_new_from_unix_local(btime + (gint64)(p->start / proc_hz));
		g_autofree char *ws = when ? g_date_time_format(when, "%-e %B %Y, %-l:%M %p") : g_strdup("—");
		snprintf(s[8], sizeof s[8], "%s", g_strstrip(ws));
		g_autofree char *cmd = NULL;
		{
			gsize clen;
			int cerr;
			cmd = read_whole(in->pid, "cmdline", &clen, &cerr);
			if (cmd) {
				for (gsize i = 0; i + 1 < clen; i++)
					if (!cmd[i])
						cmd[i] = ' ';
			}
		}
		snprintf(s[9], sizeof s[9], "%s", cmd && *cmd ? cmd : "—");
		for (int i = 0; i < 10; i++)
			set_label(in->stat[i], s[i]);
	} else if (page == T_FILES) {
		if (in->since[T_FILES]++ % 5 == 0)
			read_files(in);
	} else if (page == T_ENV) {
		if (in->since[T_ENV]++ % 15 == 0)
			read_env(in);
	}
}

void inspect_update(void)
{
	for (GList *l = open_list; l; l = l->next)
		fill(l->data);
}

/* ---- Building ---- */

static GtkWidget *info_row(GtkWidget *grid, int row, const char *key)
{
	GtkWidget *k = gtk_label_new(key);
	act_add_class(k, "key");
	gtk_label_set_xalign(GTK_LABEL(k), 1);
	GtkWidget *v = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(v), 0);
	gtk_label_set_selectable(GTK_LABEL(v), TRUE);
	gtk_label_set_ellipsize(GTK_LABEL(v), PANGO_ELLIPSIZE_END);
	gtk_widget_set_can_focus(v, FALSE);
	gtk_grid_attach(GTK_GRID(grid), k, 0, row, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), v, 1, row, 1, 1);
	gtk_widget_set_hexpand(v, TRUE);
	return v;
}

static GtkWidget *text_page(GtkTextBuffer **buffer, GtkWidget *above)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	if (above)
		gtk_box_pack_start(GTK_BOX(box), above, FALSE, FALSE, 0);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(sw), GTK_SHADOW_IN);
	GtkWidget *tv = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
	gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tv), FALSE);
	gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 6);
	gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 4);
	*buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv));
	g_object_set_data(G_OBJECT(*buffer), "view", tv);
	gtk_container_add(GTK_CONTAINER(sw), tv);
	gtk_box_pack_start(GTK_BOX(box), sw, TRUE, TRUE, 0);
	return box;
}

static gboolean fill_later(gpointer data)
{
	Insp *in = g_object_get_data(G_OBJECT(data), "insp");
	if (in)
		fill(in);
	g_object_unref(data);
	return G_SOURCE_REMOVE;
}

static void on_switched(GtkNotebook *nb, GtkWidget *page, guint n, gpointer u)
{
	(void)page;
	(void)u;
	Insp *in = g_object_get_data(G_OBJECT(nb), "insp");
	if (!in)
		return;
	in->since[n] = 0;
	g_idle_add(fill_later, g_object_ref(nb));     /* after the switch: fill() asks which page is on show */
}

static void on_parent(GtkButton *b, Insp *in)
{
	(void)b;
	Proc *p = procs_find(in->pid, in->start);
	Proc *parent = p ? g_hash_table_lookup(procs_table(), GINT_TO_POINTER(p->ppid)) : NULL;
	if (parent)
		inspect_open(GTK_WINDOW(in->win), parent->pid, parent->start);
}

static void on_quit_btn(GtkButton *b, Insp *in)
{
	(void)b;
	quit_ask(GTK_WINDOW(in->win), in->pid, in->start);
}

static void on_close_btn(GtkButton *b, Insp *in)
{
	(void)b;
	gtk_widget_destroy(in->win);
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Insp *in)
{
	(void)w;
	if (e->keyval == GDK_KEY_Escape || ((e->state & CMD_MASK) && gdk_keyval_to_lower(e->keyval) == GDK_KEY_w)) {
		gtk_widget_destroy(in->win);
		return TRUE;
	}
	return FALSE;
}

static void on_destroy(GtkWidget *w, Insp *in)
{
	(void)w;
	open_list = g_list_remove(open_list, in);
	g_object_set_data(G_OBJECT(in->notebook), "insp", NULL);
	g_free(in->name);
	g_free(in);
}

void inspect_open(GtkWindow *parent, int pid, unsigned long long start)
{
	for (GList *l = open_list; l; l = l->next) {
		Insp *in = l->data;
		if (in->pid == pid && in->start == start) {
			gtk_window_present(GTK_WINDOW(in->win));
			return;
		}
	}
	Proc *p = procs_find(pid, start);
	if (!p)
		return;
	Insp *in = g_new0(Insp, 1);
	in->pid = pid;
	in->start = start;
	in->name = g_strdup(p->name);
	open_list = g_list_prepend(open_list, in);

	in->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	act_add_class(in->win, "g4-inspect");
	g_autofree char *title = g_strdup_printf("%s (%d)", p->name, pid);
	gtk_window_set_title(GTK_WINDOW(in->win), title);
	gtk_window_set_transient_for(GTK_WINDOW(in->win), parent);
	gtk_window_set_destroy_with_parent(GTK_WINDOW(in->win), TRUE);
	gtk_window_set_default_size(GTK_WINDOW(in->win), 560, 480);
	gtk_window_set_icon_name(GTK_WINDOW(in->win), "g4-activity");
	g_signal_connect(in->win, "destroy", G_CALLBACK(on_destroy), in);
	g_signal_connect(in->win, "key-press-event", G_CALLBACK(on_key), in);

	GtkWidget *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_container_set_border_width(GTK_CONTAINER(v), 14);
	gtk_container_add(GTK_CONTAINER(in->win), v);

	/* The head: icon and name, then parent, user, processor and state. */
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GdkPixbuf *icon = act_icon(p->icon ? p->icon : "application-x-executable", 48);
	GtkWidget *img = icon ? gtk_image_new_from_pixbuf(icon) : gtk_image_new();
	gtk_widget_set_size_request(img, 48, 48);
	gtk_widget_set_valign(img, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(head), img, FALSE, FALSE, 0);
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(g), 8);
	gtk_grid_set_row_spacing(GTK_GRID(g), 2);
	GtkWidget *name = gtk_label_new(p->name);
	act_add_class(name, "name");
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_grid_attach(GTK_GRID(g), name, 0, 0, 2, 1);
	GtkWidget *pk = gtk_label_new("Parent Process:");
	act_add_class(pk, "key");
	gtk_label_set_xalign(GTK_LABEL(pk), 1);
	in->parent_btn = gtk_button_new_with_label("");
	act_add_class(in->parent_btn, "link");
	gtk_widget_set_can_focus(in->parent_btn, FALSE);
	gtk_widget_set_halign(in->parent_btn, GTK_ALIGN_START);
	gtk_widget_set_tooltip_text(in->parent_btn, "Inspect the process that started this one");
	g_signal_connect(in->parent_btn, "clicked", G_CALLBACK(on_parent), in);
	gtk_grid_attach(GTK_GRID(g), pk, 0, 1, 1, 1);
	gtk_grid_attach(GTK_GRID(g), in->parent_btn, 1, 1, 1, 1);
	GtkWidget *pidl = info_row(g, 2, "PID:");
	g_autofree char *pids = g_strdup_printf("%d", pid);
	gtk_label_set_text(GTK_LABEL(pidl), pids);
	in->user = info_row(g, 3, "User:");
	in->cpu = info_row(g, 4, "% CPU:");
	in->state = info_row(g, 5, "State:");
	gtk_box_pack_start(GTK_BOX(head), g, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(v), head, FALSE, FALSE, 0);

	in->notebook = gtk_notebook_new();
	g_object_set_data(G_OBJECT(in->notebook), "insp", in);

	GtkWidget *mg = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(mg), 8);
	gtk_grid_set_row_spacing(GTK_GRID(mg), 3);
	static const char *mkeys[] = {"Real Memory Size:", "Private Memory Size:", "Shared Memory Size:",
				      "Proportional Size:", "Virtual Memory Size:", "Swapped Out:"};
	for (int i = 0; i < 6; i++)
		in->mem[i] = info_row(mg, i, mkeys[i]);
	gtk_widget_set_tooltip_text(in->mem[3], "Its share of memory, with what it shares divided among those sharing it");
	gtk_notebook_append_page(GTK_NOTEBOOK(in->notebook), text_page(&in->maps, mg), gtk_label_new("Memory"));

	GtkWidget *sg = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(sg), 8);
	gtk_grid_set_row_spacing(GTK_GRID(sg), 5);
	static const char *skeys[] = {"Threads:", "CPU Time:", "Context Switches:", "Page Faults:", "Disk Reads:",
				      "Disk Writes:", "Nice:", "Priority:", "Started:", "Command:"};
	for (int i = 0; i < 10; i++)
		in->stat[i] = info_row(sg, i, skeys[i]);
	gtk_label_set_ellipsize(GTK_LABEL(in->stat[9]), PANGO_ELLIPSIZE_MIDDLE);
	gtk_notebook_append_page(GTK_NOTEBOOK(in->notebook), sg, gtk_label_new("Statistics"));

	gtk_notebook_append_page(GTK_NOTEBOOK(in->notebook), text_page(&in->files, NULL), gtk_label_new("Open Files and Ports"));
	gtk_notebook_append_page(GTK_NOTEBOOK(in->notebook), text_page(&in->env, NULL), gtk_label_new("Environment"));
	g_signal_connect(in->notebook, "switch-page", G_CALLBACK(on_switched), NULL);
	gtk_box_pack_start(GTK_BOX(v), in->notebook, TRUE, TRUE, 0);

	GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	in->quit = gtk_button_new_with_label("Quit…");
	GtkWidget *close = gtk_button_new_with_label("Close");
	g_signal_connect(in->quit, "clicked", G_CALLBACK(on_quit_btn), in);
	g_signal_connect(close, "clicked", G_CALLBACK(on_close_btn), in);
	gtk_box_pack_end(GTK_BOX(buttons), close, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(buttons), in->quit, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(v), buttons, FALSE, FALSE, 0);

	fill(in);
	gtk_widget_show_all(in->win);
}
