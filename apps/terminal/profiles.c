/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Terminal's profiles (the Mac's "settings") and the preferences file. */
#include "terminal.h"

#include <string.h>

Settings settings;

/* The Mac's ANSI colours (Terminal.app, Snow Leopard). */
static const char *const mac_palette[16] = {
	"#000000", "#c23621", "#25bc24", "#adad27", "#492ee1", "#d338d3", "#33bbc8", "#cbcccd",
	"#818383", "#fc391f", "#31e722", "#eaec23", "#5833ff", "#f935f8", "#14f0f0", "#e9ebeb",
};

/* G4 Linux's own: the rainbow's colours on graphite (as its xfce4-terminal had them),
 * so fastfetch's G4 logo comes out right. Bright red is the rainbow's orange. */
static const char *const g4_palette[16] = {
	"#16181d", "#e03a3e", "#61bb46", "#fdb827", "#009ddc", "#963d97", "#36b5a8", "#c8ccd4",
	"#545862", "#f5821f", "#8ad46e", "#ffd36b", "#4cc2f1", "#c26cc4", "#6fd8cc", "#ffffff",
};

typedef struct {
	const char *name, *fg, *bg, *cursor, *cursor_text, *sel, *bold;
	double opacity;
	gboolean dark;
	const char *const *palette;   /* NULL: the Mac's */
} Def;

static const Def defs[] = {
	/* name       text       back       cursor     on cursor  selection  bold */
	{"G4",       "#e6e7ea", "#1d1e22", "#61bb46", "#1d1e22", "#2f5d9a", "#ffffff", 1.0,  TRUE, g4_palette},
	{"Basic",    "#000000", "#ffffff", "#7f7f7f", "#ffffff", "#b5d5ff", NULL,      1.0,  FALSE, NULL},
	{"Pro",      "#f2f2f2", "#000000", "#9a9a9a", "#000000", "#414141", "#ffffff", 0.88, TRUE, NULL},
	{"Homebrew", "#28fe14", "#000000", "#38fe27", "#000000", "#0a4c07", NULL,      1.0,  TRUE, NULL},
	{"Ocean",    "#ffffff", "#224fbc", "#9fb6ec", "#224fbc", "#216dff", NULL,      1.0,  TRUE, NULL},
};

#define N_PROFILES G_N_ELEMENTS(defs)
static Profile profiles[N_PROFILES];

static GdkRGBA rgba(const char *s)
{
	GdkRGBA c = {0, 0, 0, 1};
	if (s)
		gdk_rgba_parse(&c, s);
	return c;
}

void profiles_init(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	for (guint i = 0; i < N_PROFILES; i++) {
		const Def *d = &defs[i];
		Profile *p = &profiles[i];
		p->name = d->name;
		p->fg = rgba(d->fg);
		p->bg = rgba(d->bg);
		p->cursor = rgba(d->cursor);
		p->cursor_text = rgba(d->cursor_text);
		p->sel = rgba(d->sel);
		p->bold = rgba(d->bold);
		if (!d->bold)
			p->bold.alpha = 0;
		p->opacity = d->opacity;
		p->dark = d->dark;
		for (int k = 0; k < 16; k++)
			p->palette[k] = rgba(d->palette ? d->palette[k] : mac_palette[k]);
		/* The Mac's blue is lost on a dark background: lift it a little there. */
		if (d->dark && !d->palette) {
			p->palette[4] = rgba("#5c6cff");
			p->palette[12] = rgba("#8090ff");
		}
	}
}

int profile_count(void) { return N_PROFILES; }

const Profile *profile_nth(int i)
{
	return i >= 0 && i < (int)N_PROFILES ? &profiles[i] : NULL;
}

const Profile *profile_find(const char *name)
{
	for (guint i = 0; name && i < N_PROFILES; i++)
		if (!g_ascii_strcasecmp(profiles[i].name, name))
			return &profiles[i];
	return NULL;
}

const Profile *profile_default(void)
{
	const Profile *p = profile_find(settings.profile);
	return p ? p : &profiles[0];
}

static char *hex(const GdkRGBA *c, double alpha)
{
	return g_strdup_printf("rgba(%d,%d,%d,%.2f)", (int)(c->red * 255 + .5), (int)(c->green * 255 + .5),
			       (int)(c->blue * 255 + .5), alpha);
}

/* Each profile's scroll bar, in its own colours. */
char *profiles_css(void)
{
	GString *s = g_string_new(NULL);
	for (guint i = 0; i < N_PROFILES; i++) {
		const Profile *p = &profiles[i];
		g_autofree char *cls = g_ascii_strdown(p->name, -1);
		g_autofree char *bg = hex(&p->bg, 1), *bgt = hex(&p->bg, p->opacity);
		g_autofree char *line = hex(&p->fg, .10), *thumb = hex(&p->fg, p->dark ? .32 : .28),
				*hover = hex(&p->fg, .5);
		g_string_append_printf(s,
			".term-page.profile-%s scrollbar { background-color: %s; border: none;"
			" border-left: 1px solid %s; }\n"
			".translucent .term-page.profile-%s scrollbar { background-color: %s; }\n"
			".term-page.profile-%s scrollbar slider { background-color: %s; }\n"
			".term-page.profile-%s scrollbar slider:hover,"
			" .term-page.profile-%s scrollbar slider:active { background-color: %s; }\n",
			cls, bg, line, cls, bgt, cls, thumb, cls, cls, hover);
	}
	return g_string_free(s, FALSE);
}

/* ---- ~/.config/g4linux/terminal.ini ---- */

static char *settings_path(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "terminal.ini", NULL);
}

void settings_load(void)
{
	g_free(settings.profile);
	g_free(settings.font);
	settings.profile = g_strdup("G4");
	settings.font = g_strdup("JetBrains Mono");
	settings.font_size = 12;

	g_autofree char *path = settings_path();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
		return;
	g_autofree char *profile = g_key_file_get_string(k, "Terminal", "profile", NULL);
	if (profile_find(profile)) {
		g_free(settings.profile);
		settings.profile = g_strdup(profile_find(profile)->name);
	}
	g_autofree char *font = g_key_file_get_string(k, "Terminal", "font", NULL);
	if (font && *font) {
		g_free(settings.font);
		settings.font = g_strstrip(g_strdup(font));
	}
	GError *e = NULL;
	int size = g_key_file_get_integer(k, "Terminal", "font-size", &e);
	if (!e && size >= 6 && size <= 48)
		settings.font_size = size;
	g_clear_error(&e);
}

void settings_save(void)
{
	g_autofree char *path = settings_path();
	g_autofree char *dir = g_path_get_dirname(path);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_load_from_file(k, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_string(k, "Terminal", "profile", settings.profile);
	g_key_file_set_string(k, "Terminal", "font", settings.font);
	g_key_file_set_integer(k, "Terminal", "font-size", settings.font_size);
	g_autoptr(GError) err = NULL;
	if (!g_key_file_save_to_file(k, path, &err))
		g_printerr("g4-terminal: can't save %s: %s\n", path, err->message);
}
