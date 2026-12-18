/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Programs, as the Dock sees them: for the switcher (Command-Tab) and Force Quit.
 *
 * A window's program is what the Dock shows it as. Its dock.conf entry if one matches
 * (Match: the window's role, then its WM_CLASS name, then its class, as g4-shell looks;
 * so Claude, a g4-terminal with the role "claude", is Claude, not Terminal); else its
 * Applications entry's name and icon (by its WM_CLASS name or class, the reverse-DNS
 * way too: org.xfce.mousepad is mousepad); else its class. Its icon: the Dock's picture
 * (/usr/share/g4linux/icons/{mac,dock,apps}/NAME.png), else the one the window gives
 * itself, else G4 Linux's plain program. Icons are kept at the sizes drawn (at most
 * MAX_ICONS of them), each program's read once, when its first window has opened and
 * nothing else is happening.
 *
 * (G4_ROOT, for tests: where /usr/share/g4linux and /Applications are.) */
#include "wm.h"

#include <ctype.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_ICONS 64

static const char *prefix(void)
{
	static const char *p;
	if (!p)
		p = getenv("G4_ROOT") ? getenv("G4_ROOT") : "";
	return p;
}

/* ---- dock.conf ---- */

typedef struct {
	char *name;
	char *icon;
	char **match;
} DockItem;

static GPtrArray *dock_items;
static char *dock_loaded;          /* which file, and when it was changed */
static time_t dock_mtime;

static void dock_item_free(gpointer p)
{
	DockItem *d = p;
	g_free(d->name);
	g_free(d->icon);
	g_strfreev(d->match);
	g_free(d);
}

static void dock_load(void)
{
	/* The person's own, if it reads; else G4 Linux's (as g4-shell chooses). */
	const char *cfg = getenv("XDG_CONFIG_HOME");
	char *own = cfg && *cfg ? g_build_filename(cfg, "g4linux", "dock.conf", NULL)
				: g_build_filename(g_get_home_dir(), ".config", "g4linux", "dock.conf", NULL);
	char *ours = g_strconcat(prefix(), "/usr/share/g4linux/shell/dock.conf", NULL);
	struct stat st;
	const char *path = stat(own, &st) == 0 ? own : stat(ours, &st) == 0 ? ours : NULL;
	if (dock_items && path && dock_loaded && !strcmp(path, dock_loaded) && st.st_mtime == dock_mtime) {
		g_free(own);
		g_free(ours);
		return;
	}
	if (dock_items)
		g_ptr_array_free(dock_items, TRUE);
	dock_items = g_ptr_array_new_with_free_func(dock_item_free);
	g_free(dock_loaded);
	dock_loaded = path ? g_strdup(path) : NULL;
	dock_mtime = path ? st.st_mtime : 0;
	GKeyFile *k = g_key_file_new();
	if (path && !g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL) && path == own)
		g_key_file_load_from_file(k, ours, G_KEY_FILE_NONE, NULL);
	gchar **groups = g_key_file_get_groups(k, NULL);
	for (gchar **g = groups; g && *g; g++) {
		char **match = g_key_file_get_string_list(k, *g, "Match", NULL, NULL);
		if (!match)
			continue;           /* (a folder, or Applications: never a window's) */
		DockItem *d = g_new0(DockItem, 1);
		d->name = g_strdup(*g);
		d->icon = g_key_file_get_string(k, *g, "Icon", NULL);
		d->match = match;
		g_ptr_array_add(dock_items, d);
	}
	g_strfreev(groups);
	g_key_file_free(k);
	g_free(own);
	g_free(ours);
}

static DockItem *dock_match(const char *s)
{
	for (guint i = 0; s && *s && i < dock_items->len; i++) {
		DockItem *d = dock_items->pdata[i];
		for (char **m = d->match; *m; m++)
			if (!g_ascii_strcasecmp(*m, s))
				return d;
	}
	return NULL;
}

/* ---- The Applications folder ---- */

typedef struct {
	char *name;
	char *icon;
} Known;

static GHashTable *known;
static time_t known_mtime[2];

static void known_free(gpointer p)
{
	Known *k = p;
	g_free(k->name);
	g_free(k->icon);
	g_free(k);
}

/* The program a launcher runs: "g4-run web g4-browser --x" is g4-browser. */
static char *program_of(const char *exec)
{
	gchar **argv = NULL;
	if (!exec || !g_shell_parse_argv(exec, NULL, &argv, NULL))
		return NULL;
	int i = 0;
	if (argv[i] && g_str_has_suffix(argv[i], "g4-run"))
		i += argv[i + 1] ? 2 : 1;
	while (argv[i] && strchr(argv[i], '=') && argv[i][0] != '-')
		i++;
	char *p = argv[i] ? g_path_get_basename(argv[i]) : NULL;
	g_strfreev(argv);
	return p;
}

static void known_load(void)
{
	char *dirs[2] = {g_strconcat(prefix(), "/Applications", NULL),
			 g_strconcat(prefix(), "/Applications/Utilities", NULL)};
	time_t m[2] = {0, 0};
	struct stat st;
	for (int d = 0; d < 2; d++)
		m[d] = stat(dirs[d], &st) == 0 ? st.st_mtime : 0;
	if (known && m[0] == known_mtime[0] && m[1] == known_mtime[1]) {
		g_free(dirs[0]);
		g_free(dirs[1]);
		return;
	}
	if (known)
		g_hash_table_destroy(known);
	known = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, known_free);
	for (int d = 0; d < 2; d++) {
		known_mtime[d] = m[d];
		GDir *dir = g_dir_open(dirs[d], 0, NULL);
		const char *n;
		while (dir && (n = g_dir_read_name(dir))) {
			if (!g_str_has_suffix(n, ".desktop"))
				continue;
			char *path = g_build_filename(dirs[d], n, NULL);
			GKeyFile *k = g_key_file_new();
			if (g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL)) {
				char *exec = g_key_file_get_string(k, "Desktop Entry", "Exec", NULL);
				char *prog = program_of(exec);
				/* (Many launchers run the terminal: it's never named for one of them.) */
				if (prog && strcmp(prog, "g4-terminal") && strcmp(prog, "xfce4-terminal") &&
				    !g_hash_table_contains(known, prog)) {
					Known *it = g_new0(Known, 1);
					it->name = g_key_file_get_locale_string(k, "Desktop Entry", "Name", NULL, NULL);
					it->icon = g_key_file_get_string(k, "Desktop Entry", "Icon", NULL);
					g_hash_table_insert(known, prog, it);
					prog = NULL;
				}
				g_free(prog);
				g_free(exec);
			}
			g_key_file_free(k);
			g_free(path);
		}
		if (dir)
			g_dir_close(dir);
		g_free(dirs[d]);
	}
}

static Known *known_for(const char *name, const char *class)
{
	const char *by[] = {name, class};
	for (int i = 0; i < 2; i++) {
		if (!by[i] || !*by[i])
			continue;
		char *low = g_ascii_strdown(by[i], -1);
		const char *dot = strrchr(low, '.');
		Known *k = g_hash_table_lookup(known, low);
		if (!k && dot && dot[1])
			k = g_hash_table_lookup(known, dot + 1);
		g_free(low);
		if (k)
			return k;
	}
	return NULL;
}

/* ---- A window's program ---- */

static char *read_role(Window w)
{
	Atom type;
	int format;
	unsigned long n, left;
	unsigned char *data = NULL;
	char *role = NULL;
	if (XGetWindowProperty(dpy, w, XInternAtom(dpy, "WM_WINDOW_ROLE", False), 0, 64, False, XA_STRING, &type,
			       &format, &n, &left, &data) == Success && data && n && format == 8)
		role = g_strndup((char *)data, n);
	if (data)
		XFree(data);
	return role;
}

void apps_refresh(void)
{
	dock_load();
	known_load();
}

static void resolve(Client *c)
{
	if (c->app_key)
		return;
	if (!dock_items)
		dock_load();
	char *role = read_role(c->win);
	const char *by[] = {role, c->res_name, c->res_class};
	DockItem *d = NULL;
	for (int i = 0; i < 3 && !d; i++)
		d = dock_match(by[i]);
	if (d) {
		c->app_key = g_strconcat("dock:", d->name, NULL);
		c->app_name = g_strdup(d->name);
		c->app_icon = g_strdup(d->icon);
	} else {
		if (!known)
			known_load();
		Known *k = known_for(c->res_name, c->res_class);
		const char *cls = c->res_class && *c->res_class ? c->res_class : c->res_name;
		if (cls && *cls) {
			c->app_key = g_strconcat("class:", cls, NULL);
			if (k && k->name) {
				c->app_name = g_strdup(k->name);
			} else {
				c->app_name = g_strdup(cls);
				c->app_name[0] = (char)toupper((unsigned char)c->app_name[0]);
			}
			c->app_icon = k && k->icon ? g_strdup(k->icon) : g_ascii_strdown(cls, -1);
		} else {
			/* (No WM_CLASS: a program of its own, named by its window.) */
			c->app_key = g_strdup_printf("win:%lx", c->win);
			c->app_name = g_strdup(c->name && *c->name ? c->name : "Untitled");
			c->app_icon = NULL;
		}
	}
	g_free(role);
}

const char *app_key(Client *c)
{
	resolve(c);
	return c->app_key;
}

const char *app_name(Client *c)
{
	resolve(c);
	return c->app_name;
}

/* Its WM_CLASS or role changed (or it's going): worked out again when next asked. */
void app_forget(Client *c)
{
	g_free(c->app_key);
	g_free(c->app_name);
	g_free(c->app_icon);
	c->app_key = c->app_name = c->app_icon = NULL;
}

/* A window that counts as one of a program's, for the switcher and Force Quit: the
 * windows people use (and their dialogs), not panels, menus or g4-wm's own. */
bool app_window(Client *c)
{
	if (c->managing || c->skip_taskbar || fq_is_own(c->win))
		return false;
	if (c->type != T_NORMAL && c->type != T_DIALOG && c->type != T_UTILITY)
		return false;
	return focusable(c);
}

/* ---- Icons ---- */

static GHashTable *icons;          /* "key@size" -> the picture at that size */

static cairo_surface_t *png(const char *path)
{
	if (!g_str_has_suffix(path, ".png") || access(path, R_OK))
		return NULL;
	cairo_surface_t *s = cairo_image_surface_create_from_png(path);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(s);
		return NULL;
	}
	return s;
}

/* The Dock's picture by name: the Mac's own (a personal build), the Mac-style one, G4
 * Linux's own; or a full path. */
static cairo_surface_t *picture_named(const char *name)
{
	if (!name || !*name)
		return NULL;
	if (name[0] == '/')
		return png(name);
	static const char *dirs[] = {"mac", "dock", "apps"};
	for (int i = 0; i < 3; i++) {
		char *p = g_strdup_printf("%s/usr/share/g4linux/icons/%s/%s.png", prefix(), dirs[i], name);
		cairo_surface_t *s = png(p);
		g_free(p);
		if (s)
			return s;
	}
	return NULL;
}

/* A picture at a size, square, in the middle; a small one not blown up past 1.5 times
 * (it would be blurred: smaller, it's sharp). */
static cairo_surface_t *at_size(cairo_surface_t *src, int size)
{
	int w = cairo_image_surface_get_width(src), h = cairo_image_surface_get_height(src);
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
	if (w <= 0 || h <= 0)
		return out;
	double k = (double)size / MAX(w, h);
	if (k > 1.5)
		k = 1.5;
	cairo_t *cr = cairo_create(out);
	cairo_translate(cr, (size - w * k) / 2, (size - h * k) / 2);
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, src, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), k < 1 ? CAIRO_FILTER_GOOD : CAIRO_FILTER_BILINEAR);
	cairo_paint(cr);
	cairo_destroy(cr);
	return out;
}

/* A program's icon at a size (kept: not to be freed). */
cairo_surface_t *app_icon(Client *c, int size)
{
	resolve(c);
	if (!icons)
		icons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)cairo_surface_destroy);
	char *key = g_strdup_printf("%s@%d", c->app_key, size);
	cairo_surface_t *s = g_hash_table_lookup(icons, key);
	if (s) {
		g_free(key);
		return s;
	}
	cairo_surface_t *src = picture_named(c->app_icon);
	if (src) {
		s = at_size(src, size);
		cairo_surface_destroy(src);
	} else if ((s = client_icon(c, size))) {
		/* (The one it gives itself, already at the size.) */
	} else if ((src = picture_named("program"))) {
		s = at_size(src, size);
		cairo_surface_destroy(src);
	} else {
		s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
		cairo_t *cr = cairo_create(s);
		cairo_rectangle(cr, size * 0.15, size * 0.2, size * 0.7, size * 0.6);
		cairo_set_source_rgb(cr, 0.78, 0.8, 0.84);
		cairo_fill(cr);
		cairo_destroy(cr);
	}
	/* (Kept within bounds: past MAX_ICONS, started afresh.) */
	if (g_hash_table_size(icons) >= MAX_ICONS)
		g_hash_table_remove_all(icons);
	g_hash_table_insert(icons, key, s);
	return s;
}

/* Windows opened since: their programs worked out, and the switcher's icons read, now,
 * while nothing else is happening (so the switcher shows at once). */
static bool pending;

void apps_note_new(void)
{
	pending = true;
}

static double ms_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

void apps_warm(void)
{
	if (!pending)
		return;
	double t0 = ms_now();
	int n = 0;
	for (Client *c = clients; c; c = c->next) {
		if (c->app_key || !app_window(c))
			continue;
		/* (A window at a time: anything happening comes first, the rest after.) */
		if (n && XPending(dpy))
			return;
		resolve(c);
		app_icon(c, switcher_icon_size());
		n++;
	}
	pending = false;
	switcher_prepare();
	if (n)
		debug("apps: %d new window(s)' programs and icons in %.1f ms", n, ms_now() - t0);
}

/* Once, as g4-wm starts: dock.conf, the Applications folder and the switcher's font,
 * so nothing of that waits for the first window or the first Command-Tab. */
void apps_start(void)
{
	double t0 = ms_now();
	apps_refresh();
	switcher_prepare_font();
	debug("apps: ready in %.1f ms", ms_now() - t0);
}

/* ---- The compositor ---- */

bool compositor_on(void)
{
	static Atom sel;
	if (!sel) {
		char name[32];
		snprintf(name, sizeof name, "_NET_WM_CM_S%d", scr);
		sel = XInternAtom(dpy, name, False);
	}
	return XGetSelectionOwner(dpy, sel) != None;
}

/* ---- Programs that mustn't be force quit ---- */

static bool protected_name(const char *s)
{
	static const char *names[] = {"g4-shell", "g4-wm", "g4-compositor", "g4-lock", "g4-lock-ui", "g4-lock-auth",
				      "g4-session", "g4-settingsd", "g4-polkit-agent", "g4-dm", "Xorg", "X", "Xvfb",
				      "Xephyr"};
	for (size_t i = 0; s && i < sizeof names / sizeof *names; i++)
		if (!g_ascii_strcasecmp(s, names[i]))
			return true;
	return false;
}

/* The desktop itself (the menu bar and Dock, g4-wm, the compositor, the lock, the
 * session and what keeps it): never listed, never ended. By its WM_CLASS and by its
 * process's name, and never g4-wm's own process or the one that started it. */
bool app_protected(Client *c)
{
	if (fq_is_own(c->win) || protected_name(c->res_name) || protected_name(c->res_class))
		return true;
	if (c->pid) {
		if (c->pid == getpid() || c->pid == getppid() || c->pid <= 1)
			return true;
		char path[64], comm[64] = "";
		snprintf(path, sizeof path, "/proc/%d/comm", (int)c->pid);
		FILE *f = fopen(path, "r");
		if (f) {
			if (fgets(comm, sizeof comm, f))
				comm[strcspn(comm, "\n")] = 0;
			fclose(f);
		}
		if (protected_name(comm))
			return true;
	}
	return false;
}
