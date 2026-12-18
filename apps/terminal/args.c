/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Terminal's command line: xfce4-terminal's options (those G4 Linux uses, and the
 * rest accepted and ignored), so g4-terminal can stand in for it anywhere. */
#include "terminal.h"

#include <stdio.h>
#include <string.h>

enum {
	O_EXECUTE, O_COMMAND, O_TITLE, O_WORKDIR, O_HOLD, O_GEOMETRY, O_ROLE, O_TAB, O_WINDOW,
	O_MAXIMIZE, O_FULLSCREEN, O_MINIMIZE, O_DISABLE_SERVER, O_PROFILE, O_FONT, O_ZOOM,
	O_PREFERENCES, O_HELP, O_VERSION, O_IGNORE, O_IGNORE_VALUE,
};

typedef struct {
	const char *name;
	char letter;
	gboolean value;
	int id;
} Opt;

static const Opt opts[] = {
	{"execute", 'x', FALSE, O_EXECUTE},
	{"command", 'e', TRUE, O_COMMAND},
	{"title", 'T', TRUE, O_TITLE},
	{"initial-title", 0, TRUE, O_TITLE},
	{"working-directory", 0, TRUE, O_WORKDIR},
	{"default-working-directory", 0, TRUE, O_WORKDIR},
	{"hold", 'H', FALSE, O_HOLD},
	{"geometry", 0, TRUE, O_GEOMETRY},
	{"role", 0, TRUE, O_ROLE},
	{"tab", 0, FALSE, O_TAB},
	{"window", 0, FALSE, O_WINDOW},
	{"maximize", 0, FALSE, O_MAXIMIZE},
	{"fullscreen", 0, FALSE, O_FULLSCREEN},
	{"minimize", 0, FALSE, O_MINIMIZE},
	{"disable-server", 0, FALSE, O_DISABLE_SERVER},
	{"profile", 0, TRUE, O_PROFILE},
	{"font", 0, TRUE, O_FONT},
	{"zoom", 0, TRUE, O_ZOOM},
	{"preferences", 0, FALSE, O_PREFERENCES},
	{"help", 'h', FALSE, O_HELP},
	{"version", 'V', FALSE, O_VERSION},
	/* xfce4-terminal's others: nothing to do here. */
	{"icon", 'I', TRUE, O_IGNORE_VALUE},
	{"display", 0, TRUE, O_IGNORE_VALUE},
	{"startup-id", 0, TRUE, O_IGNORE_VALUE},
	{"dynamic-title-mode", 0, TRUE, O_IGNORE_VALUE},
	{"color-text", 0, TRUE, O_IGNORE_VALUE},
	{"color-bg", 0, TRUE, O_IGNORE_VALUE},
	{"color-table", 0, TRUE, O_IGNORE_VALUE},
	{"sm-client-id", 0, TRUE, O_IGNORE_VALUE},
	{"default-display", 0, TRUE, O_IGNORE_VALUE},
	{"load-config", 0, TRUE, O_IGNORE_VALUE},
	{"save-config", 0, TRUE, O_IGNORE_VALUE},
	{"class", 0, TRUE, O_IGNORE_VALUE},
	{"active-tab", 0, FALSE, O_IGNORE},
	{"show-menubar", 0, FALSE, O_IGNORE},
	{"hide-menubar", 0, FALSE, O_IGNORE},
	{"show-borders", 0, FALSE, O_IGNORE},
	{"hide-borders", 0, FALSE, O_IGNORE},
	{"show-toolbar", 0, FALSE, O_IGNORE},
	{"hide-toolbar", 0, FALSE, O_IGNORE},
	{"show-scrollbar", 0, FALSE, O_IGNORE},
	{"hide-scrollbar", 0, FALSE, O_IGNORE},
	{"drop-down", 0, FALSE, O_IGNORE},
};

void print_usage(void)
{
	printf("Usage: g4-terminal [OPTION...]\n"
	       "Open a Terminal window: a login shell in your home folder, or a command.\n"
	       "\n"
	       "  -x, --execute CMD ARGS...    run the rest of the command line\n"
	       "  -e, --command=\"CMD ARGS\"     run this command\n"
	       "  -T, --title=TITLE            the window's title\n"
	       "      --working-directory=DIR  start in DIR\n"
	       "  -H, --hold                   keep the window open when the command ends\n"
	       "      --geometry=COLSxROWS[+X+Y]  the window's size, in characters\n"
	       "      --role=ROLE              the window's role (WM_WINDOW_ROLE)\n"
	       "      --profile=NAME           G4, Basic, Pro, Homebrew or Ocean\n"
	       "      --font=\"FAMILY SIZE\"     a font of its own\n"
	       "      --zoom=FACTOR            text this many times the usual size\n"
	       "      --tab                    a new tab: in the window opened before it on this\n"
	       "                               command line, or else the newest window\n"
	       "      --window                 a new window (options after it are for it)\n"
	       "      --maximize, --fullscreen, --minimize\n"
	       "      --preferences            open Preferences\n"
	       "      --disable-server         a process of its own for this window\n"
	       "  -h, --help                   this\n"
	       "  -V, --version                Terminal's version\n"
	       "\n"
	       "xfce4-terminal's other options are accepted and ignored.\n");
}

static Spec *spec_new(gboolean tab)
{
	Spec *s = g_new0(Spec, 1);
	s->tab = tab;
	s->zoom = 1;
	return s;
}

static void spec_free(gpointer p)
{
	Spec *s = p;
	g_strfreev(s->argv);
	g_free(s->title);
	g_free(s->role);
	g_free(s->workdir);
	g_free(s->profile);
	g_free(s->font);
	g_free(s);
}

void request_free(Request *r)
{
	if (!r)
		return;
	g_ptr_array_free(r->specs, TRUE);
	g_free(r);
}

/* COLSxROWS, then perhaps +X+Y (or -X-Y: from the right or bottom, taken as 0). */
static gboolean parse_geometry(const char *g, Spec *s)
{
	char *end;
	long c = strtol(g, &end, 10);
	if (end == g || (*end != 'x' && *end != 'X'))
		return FALSE;
	const char *r = end + 1;
	long rows = strtol(r, &end, 10);
	if (end == r || c < 10 || rows < 2 || c > 1000 || rows > 1000)
		return FALSE;
	s->cols = (int)c;
	s->rows = (int)rows;
	if (*end == '+' || *end == '-') {
		char sx = *end;
		long x = strtol(end + 1, &end, 10);
		if (*end != '+' && *end != '-')
			return FALSE;
		char sy = *end;
		long y = strtol(end + 1, &end, 10);
		s->x = sx == '+' ? (int)x : 0;
		s->y = sy == '+' ? (int)y : 0;
		s->has_pos = TRUE;
	}
	return *end == '\0';
}

static const Opt *find_long(const char *name, size_t len)
{
	for (guint i = 0; i < G_N_ELEMENTS(opts); i++)
		if (strlen(opts[i].name) == len && !strncmp(opts[i].name, name, len))
			return &opts[i];
	return NULL;
}

static const Opt *find_short(char c)
{
	for (guint i = 0; i < G_N_ELEMENTS(opts); i++)
		if (opts[i].letter == c)
			return &opts[i];
	return NULL;
}

Request *request_parse(char **argv, GError **error)
{
	Request *r = g_new0(Request, 1);
	r->specs = g_ptr_array_new_with_free_func(spec_free);
	Spec *s = NULL;   /* the window or tab the options are for */

	for (int i = 0; argv && argv[i]; i++) {
		const char *a = argv[i];
		const Opt *o = NULL;
		const char *value = NULL;
		if (a[0] == '-' && a[1] == '-' && a[2]) {
			const char *eq = strchr(a + 2, '=');
			size_t len = eq ? (size_t)(eq - (a + 2)) : strlen(a + 2);
			o = find_long(a + 2, len);
			if (!o) {
				g_printerr("g4-terminal: ignoring unknown option %s\n", a);
				continue;
			}
			if (eq)
				value = eq + 1;
		} else if (a[0] == '-' && a[1]) {
			o = find_short(a[1]);
			if (!o) {
				g_printerr("g4-terminal: ignoring unknown option %s\n", a);
				continue;
			}
			if (a[2])
				value = a + 2;   /* -T"Title" */
		} else {
			g_printerr("g4-terminal: ignoring %s (to run a command, use -x)\n", a);
			continue;
		}

		if (o->value && !value) {
			if (!argv[i + 1]) {
				g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
					    "option %s needs a value", a);
				request_free(r);
				return NULL;
			}
			value = argv[++i];
		}

		/* Options for a window or tab start one where needed. */
		switch (o->id) {
		case O_TAB:
			s = spec_new(TRUE);
			g_ptr_array_add(r->specs, s);
			continue;
		case O_WINDOW:
			s = spec_new(FALSE);
			g_ptr_array_add(r->specs, s);
			continue;
		case O_DISABLE_SERVER:
			r->non_unique = TRUE;
			continue;
		case O_PREFERENCES:
			r->prefs = TRUE;
			continue;
		case O_HELP:
			r->help = TRUE;
			continue;
		case O_VERSION:
			r->version = TRUE;
			continue;
		case O_IGNORE:
		case O_IGNORE_VALUE:
			continue;
		default:
			break;
		}
		if (!s) {
			s = spec_new(FALSE);
			g_ptr_array_add(r->specs, s);
		}

		switch (o->id) {
		case O_EXECUTE:
			if (value) {
				/* -xcmd: unusual, but it's the command */
				g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
					    "-x takes the rest of the command line (put a space after it)");
				request_free(r);
				return NULL;
			}
			if (!argv[i + 1]) {
				g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
					    "%s needs a command to run", a);
				request_free(r);
				return NULL;
			}
			g_strfreev(s->argv);
			s->argv = g_strdupv(argv + i + 1);
			goto done;
		case O_COMMAND: {
			g_strfreev(s->argv);
			s->argv = NULL;
			if (!g_shell_parse_argv(value, NULL, &s->argv, NULL)) {
				/* Not something to split into words: the shell can have it. */
				const char *sh[] = {"/bin/sh", "-c", value, NULL};
				s->argv = g_strdupv((char **)sh);
			}
			break;
		}
		case O_TITLE:
			g_free(s->title);
			s->title = g_strdup(value);
			break;
		case O_WORKDIR:
			g_free(s->workdir);
			s->workdir = g_strdup(value);
			break;
		case O_HOLD:
			s->hold = TRUE;
			break;
		case O_GEOMETRY:
			if (!parse_geometry(value, s))
				g_printerr("g4-terminal: ignoring --geometry=%s (it's COLUMNSxROWS, as 80x24)\n", value);
			break;
		case O_ROLE:
			g_free(s->role);
			s->role = g_strdup(value);
			break;
		case O_MAXIMIZE:
			s->maximize = TRUE;
			break;
		case O_FULLSCREEN:
			s->fullscreen = TRUE;
			break;
		case O_MINIMIZE:
			s->minimize = TRUE;
			break;
		case O_PROFILE:
			if (!profile_find(value)) {
				g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
					    "there's no profile %s: try G4, Basic, Pro, Homebrew or Ocean", value);
				request_free(r);
				return NULL;
			}
			g_free(s->profile);
			s->profile = g_strdup(value);
			break;
		case O_FONT:
			g_free(s->font);
			s->font = g_strdup(value);
			break;
		case O_ZOOM: {
			double z = g_ascii_strtod(value, NULL);
			if (z >= .25 && z <= 4)
				s->zoom = z;
			break;
		}
		default:
			break;
		}
	}
done:
	if (!r->specs->len && !r->prefs && !r->help && !r->version)
		g_ptr_array_add(r->specs, spec_new(FALSE));
	return r;
}
