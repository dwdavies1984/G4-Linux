/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Calculator's window: the display, the keys (Basic, Scientific or Programmer), the
 * Programmer's bits and choices, the menus, and the keyboard.
 *
 * As on the Mac it is dark whatever the theme: a dark display with big thin digits,
 * grey keys and an orange column of operations, the one waiting lit white. The keys
 * never take the keyboard's focus, so Return is always =. */
#include "calculator.h"
#include "g4menu.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CMD_MASK (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)

#define KEY_W 58
#define KEY_H 48
#define PROG_KEY_H 40
#define DISPLAY_H 78
#define PROG_DISPLAY_H 64
#define BITS_H 62

/* What a key does. */
enum {
	K_NONE, K_DIGIT, K_DIGITS, K_POINT, K_OP, K_EQUALS, K_CLEAR, K_CLEAR_ALL, K_CLEAR_ENTRY,
	K_NEG, K_PCT, K_FN, K_CONST, K_MEM, K_OPEN, K_CLOSE, K_SECOND, K_RADDEG, K_EE, K_BACK
};
/* How it looks: a digit (mid grey), a function (dark grey), an operation (orange);
 * SMALL: a smaller label. */
enum { S_DIGIT, S_FN, S_OP, S_SMALL = 8 };

typedef struct {
	const char *label, *label2;     /* Pango markup; label2: with 2nd down */
	int kind, arg, kind2, arg2;
	int style, col, row, w, h;
	const char *tip;
} KeyDef;

static const KeyDef BASIC[] = {
	{"AC", NULL, K_CLEAR, 0, 0, 0, S_FN, 0, 0, 1, 1, "Clear (Esc)"},
	{"±", NULL, K_NEG, 0, 0, 0, S_FN, 1, 0, 1, 1, "Change sign (n)"},
	{"%", NULL, K_PCT, 0, 0, 0, S_FN, 2, 0, 1, 1, "Percent (%)"},
	{"÷", NULL, K_OP, OP_DIV, 0, 0, S_OP, 3, 0, 1, 1, "Divide (/)"},
	{"7", NULL, K_DIGIT, 7, 0, 0, S_DIGIT, 0, 1, 1, 1, NULL},
	{"8", NULL, K_DIGIT, 8, 0, 0, S_DIGIT, 1, 1, 1, 1, NULL},
	{"9", NULL, K_DIGIT, 9, 0, 0, S_DIGIT, 2, 1, 1, 1, NULL},
	{"×", NULL, K_OP, OP_MUL, 0, 0, S_OP, 3, 1, 1, 1, "Multiply (*)"},
	{"4", NULL, K_DIGIT, 4, 0, 0, S_DIGIT, 0, 2, 1, 1, NULL},
	{"5", NULL, K_DIGIT, 5, 0, 0, S_DIGIT, 1, 2, 1, 1, NULL},
	{"6", NULL, K_DIGIT, 6, 0, 0, S_DIGIT, 2, 2, 1, 1, NULL},
	{"−", NULL, K_OP, OP_SUB, 0, 0, S_OP, 3, 2, 1, 1, "Subtract (-)"},
	{"1", NULL, K_DIGIT, 1, 0, 0, S_DIGIT, 0, 3, 1, 1, NULL},
	{"2", NULL, K_DIGIT, 2, 0, 0, S_DIGIT, 1, 3, 1, 1, NULL},
	{"3", NULL, K_DIGIT, 3, 0, 0, S_DIGIT, 2, 3, 1, 1, NULL},
	{"+", NULL, K_OP, OP_ADD, 0, 0, S_OP, 3, 3, 1, 1, "Add (+)"},
	{"0", NULL, K_DIGIT, 0, 0, 0, S_DIGIT, 0, 4, 2, 1, NULL},
	{".", NULL, K_POINT, 0, 0, 0, S_DIGIT, 2, 4, 1, 1, NULL},
	{"=", NULL, K_EQUALS, 0, 0, 0, S_OP, 3, 4, 1, 1, "Equals (Return)"},
	{NULL, NULL, 0, 0, 0, 0, 0, 0, 0, 0, 0, NULL},
};

#define SF (S_FN | S_SMALL)
static const KeyDef SCIENTIFIC[] = {
	{"(", NULL, K_OPEN, 0, 0, 0, SF, 0, 0, 1, 1, "Open bracket"},
	{")", NULL, K_CLOSE, 0, 0, 0, SF, 1, 0, 1, 1, "Close bracket"},
	{"mc", NULL, K_MEM, MEM_CLEAR, 0, 0, SF, 2, 0, 1, 1, "Clear the memory"},
	{"m+", NULL, K_MEM, MEM_ADD, 0, 0, SF, 3, 0, 1, 1, "Add to the memory"},
	{"m−", NULL, K_MEM, MEM_SUB, 0, 0, SF, 4, 0, 1, 1, "Subtract from the memory"},
	{"mr", NULL, K_MEM, MEM_RECALL, 0, 0, SF, 5, 0, 1, 1, "The number in the memory"},
	{"2<sup>nd</sup>", NULL, K_SECOND, 0, 0, 0, SF, 0, 1, 1, 1, "The second functions"},
	{"x<sup>2</sup>", NULL, K_FN, F_SQUARE, 0, 0, SF, 1, 1, 1, 1, NULL},
	{"x<sup>3</sup>", NULL, K_FN, F_CUBE, 0, 0, SF, 2, 1, 1, 1, NULL},
	{"x<sup>y</sup>", NULL, K_OP, OP_POW, 0, 0, SF, 3, 1, 1, 1, "x to the power y (^)"},
	{"e<sup>x</sup>", "y<sup>x</sup>", K_FN, F_EXP, K_OP, OP_YPOWX, SF, 4, 1, 1, 1, NULL},
	{"10<sup>x</sup>", "2<sup>x</sup>", K_FN, F_TENX, K_FN, F_TWOX, SF, 5, 1, 1, 1, NULL},
	{"<sup>1</sup>/x", NULL, K_FN, F_RECIP, 0, 0, SF, 0, 2, 1, 1, "One over x (r)"},
	{"<sup>2</sup>√x", NULL, K_FN, F_SQRT, 0, 0, SF, 1, 2, 1, 1, "Square root (q)"},
	{"<sup>3</sup>√x", NULL, K_FN, F_CBRT, 0, 0, SF, 2, 2, 1, 1, "Cube root"},
	{"<sup>y</sup>√x", NULL, K_OP, OP_ROOT, 0, 0, SF, 3, 2, 1, 1, "The yth root of x"},
	{"ln", "log<sub>y</sub>", K_FN, F_LN, K_OP, OP_LOGY, SF, 4, 2, 1, 1, NULL},
	{"log<sub>10</sub>", "log<sub>2</sub>", K_FN, F_LOG10, K_FN, F_LOG2, SF, 5, 2, 1, 1, NULL},
	{"x!", NULL, K_FN, F_FACT, 0, 0, SF, 0, 3, 1, 1, "Factorial (!)"},
	{"sin", "sin<sup>−1</sup>", K_FN, F_SIN, K_FN, F_ASIN, SF, 1, 3, 1, 1, NULL},
	{"cos", "cos<sup>−1</sup>", K_FN, F_COS, K_FN, F_ACOS, SF, 2, 3, 1, 1, NULL},
	{"tan", "tan<sup>−1</sup>", K_FN, F_TAN, K_FN, F_ATAN, SF, 3, 3, 1, 1, NULL},
	{"e", NULL, K_CONST, CONST_E, 0, 0, SF, 4, 3, 1, 1, "The number e"},
	{"EE", NULL, K_EE, 0, 0, 0, SF, 5, 3, 1, 1, "Times ten to the power (e)"},
	{"Rad", NULL, K_RADDEG, 0, 0, 0, SF, 0, 4, 1, 1, "Angles in radians or degrees"},
	{"sinh", "sinh<sup>−1</sup>", K_FN, F_SINH, K_FN, F_ASINH, SF, 1, 4, 1, 1, NULL},
	{"cosh", "cosh<sup>−1</sup>", K_FN, F_COSH, K_FN, F_ACOSH, SF, 2, 4, 1, 1, NULL},
	{"tanh", "tanh<sup>−1</sup>", K_FN, F_TANH, K_FN, F_ATANH, SF, 3, 4, 1, 1, NULL},
	{"π", NULL, K_CONST, CONST_PI, 0, 0, SF, 4, 4, 1, 1, "Pi (p)"},
	{"Rand", NULL, K_CONST, CONST_RAND, 0, 0, SF, 5, 4, 1, 1, "A random number between 0 and 1"},
	{NULL, NULL, 0, 0, 0, 0, 0, 0, 0, 0, 0, NULL},
};

static const KeyDef PROGRAMMER[] = {
	{"AND", NULL, K_OP, OP_AND, 0, 0, SF, 0, 0, 1, 1, "AND (&amp;)"},
	{"OR", NULL, K_OP, OP_OR, 0, 0, SF, 1, 0, 1, 1, "OR (|)"},
	{"D", NULL, K_DIGIT, 13, 0, 0, S_DIGIT, 2, 0, 1, 1, NULL},
	{"E", NULL, K_DIGIT, 14, 0, 0, S_DIGIT, 3, 0, 1, 1, NULL},
	{"F", NULL, K_DIGIT, 15, 0, 0, S_DIGIT, 4, 0, 1, 1, NULL},
	{"AC", NULL, K_CLEAR_ALL, 0, 0, 0, SF, 5, 0, 1, 1, "Clear all (Esc)"},
	{"C", NULL, K_CLEAR_ENTRY, 0, 0, 0, SF, 6, 0, 1, 1, "Clear the number"},
	{"÷", NULL, K_OP, OP_DIV, 0, 0, S_OP, 7, 0, 1, 1, "Divide (/)"},
	{"NOR", NULL, K_OP, OP_NOR, 0, 0, SF, 0, 1, 1, 1, NULL},
	{"XOR", NULL, K_OP, OP_XOR, 0, 0, SF, 1, 1, 1, 1, "XOR (^)"},
	{"A", NULL, K_DIGIT, 10, 0, 0, S_DIGIT, 2, 1, 1, 1, NULL},
	{"B", NULL, K_DIGIT, 11, 0, 0, S_DIGIT, 3, 1, 1, 1, NULL},
	{"C", NULL, K_DIGIT, 12, 0, 0, S_DIGIT, 4, 1, 1, 1, NULL},
	{"RoL", NULL, K_FN, F_ROL, 0, 0, SF, 5, 1, 1, 1, "Rotate left one bit"},
	{"RoR", NULL, K_FN, F_ROR, 0, 0, SF, 6, 1, 1, 1, "Rotate right one bit"},
	{"×", NULL, K_OP, OP_MUL, 0, 0, S_OP, 7, 1, 1, 1, "Multiply (*)"},
	{"&lt;&lt;", NULL, K_FN, F_SHL1, 0, 0, SF, 0, 2, 1, 1, "Shift left one bit"},
	{"&gt;&gt;", NULL, K_FN, F_SHR1, 0, 0, SF, 1, 2, 1, 1, "Shift right one bit"},
	{"7", NULL, K_DIGIT, 7, 0, 0, S_DIGIT, 2, 2, 1, 1, NULL},
	{"8", NULL, K_DIGIT, 8, 0, 0, S_DIGIT, 3, 2, 1, 1, NULL},
	{"9", NULL, K_DIGIT, 9, 0, 0, S_DIGIT, 4, 2, 1, 1, NULL},
	{"NOT", NULL, K_FN, F_NOT, 0, 0, SF, 5, 2, 1, 1, "NOT: every bit flipped, the one's complement (~)"},
	{"2's", NULL, K_FN, F_TWOS, 0, 0, SF, 6, 2, 1, 1, "Two's complement"},
	{"−", NULL, K_OP, OP_SUB, 0, 0, S_OP, 7, 2, 1, 1, "Subtract (-)"},
	{"X&lt;&lt;Y", NULL, K_OP, OP_SHL, 0, 0, SF, 0, 3, 1, 1, "Shift x left y bits (&lt;)"},
	{"X&gt;&gt;Y", NULL, K_OP, OP_SHR, 0, 0, SF, 1, 3, 1, 1, "Shift x right y bits (&gt;)"},
	{"4", NULL, K_DIGIT, 4, 0, 0, S_DIGIT, 2, 3, 1, 1, NULL},
	{"5", NULL, K_DIGIT, 5, 0, 0, S_DIGIT, 3, 3, 1, 1, NULL},
	{"6", NULL, K_DIGIT, 6, 0, 0, S_DIGIT, 4, 3, 1, 1, NULL},
	{"(", NULL, K_OPEN, 0, 0, 0, SF, 5, 3, 1, 1, NULL},
	{")", NULL, K_CLOSE, 0, 0, 0, SF, 6, 3, 1, 1, NULL},
	{"+", NULL, K_OP, OP_ADD, 0, 0, S_OP, 7, 3, 1, 1, "Add (+)"},
	{"<span size='small'>byte flip</span>", NULL, K_FN, F_BYTEFLIP, 0, 0, SF, 0, 4, 1, 1, "The bytes in the other order (big- and little-endian)"},
	{"<span size='small'>word flip</span>", NULL, K_FN, F_WORDFLIP, 0, 0, SF, 1, 4, 1, 1, "The 16-bit words in the other order"},
	{"1", NULL, K_DIGIT, 1, 0, 0, S_DIGIT, 2, 4, 1, 1, NULL},
	{"2", NULL, K_DIGIT, 2, 0, 0, S_DIGIT, 3, 4, 1, 1, NULL},
	{"3", NULL, K_DIGIT, 3, 0, 0, S_DIGIT, 4, 4, 1, 1, NULL},
	{"mod", NULL, K_OP, OP_MOD, 0, 0, SF, 5, 4, 1, 1, "The remainder (%)"},
	{"±", NULL, K_NEG, 0, 0, 0, SF, 6, 4, 1, 1, "Change sign (n)"},
	{"=", NULL, K_EQUALS, 0, 0, 0, S_OP, 7, 4, 1, 2, "Equals (Return)"},
	{"FF", NULL, K_DIGITS, 1, 0, 0, SF, 0, 5, 1, 1, NULL},
	{"00", NULL, K_DIGITS, 0, 0, 0, SF, 1, 5, 1, 1, NULL},
	{"0", NULL, K_DIGIT, 0, 0, 0, S_DIGIT, 2, 5, 3, 1, NULL},
	{"⌫", NULL, K_BACK, 0, 0, 0, SF, 5, 5, 2, 1, "Delete the last digit (Backspace)"},
	{NULL, NULL, 0, 0, 0, 0, 0, 0, 0, 0, 0, NULL},
};

typedef struct {
	int mode, base, bits;
	gboolean degrees, tape, seps, is_signed;
	int places;                     /* -1: as many as there are */
} Settings;

typedef struct {
	GtkWindow *win;
	GtkWidget *box, *display, *bits, *strip, *grid;
	GtkWidget *b_base[3], *b_bits[4], *b_signed;
	GPtrArray *keys;
	gboolean syncing;
	char **test;
	int test_i;
	guint test_id;
} Win;

GtkApplication *calc_app;
static Win *W;
static Calc calc;
static Settings settings = {MODE_BASIC, 10, 64, TRUE, FALSE, TRUE, FALSE, -1};
static GtkCssProvider *css;

static const int BASES[3] = {16, 10, 8};
static const int WORDS[4] = {8, 16, 32, 64};

static void refresh(void);
static void menus_refresh(void);
static void build_mode(void);

/* ---- Settings: ~/.config/g4linux/calculator.conf ---- */

static char *settings_file(void)
{
	return g_build_filename(g_get_user_config_dir(), "g4linux", "calculator.conf", NULL);
}

static void settings_load(void)
{
	g_autofree char *file = settings_file();
	g_autoptr(GKeyFile) kf = g_key_file_new();
	if (!g_key_file_load_from_file(kf, file, G_KEY_FILE_NONE, NULL))
		return;
	GError *e = NULL;
	g_autofree char *mode = g_key_file_get_string(kf, "Calculator", "mode", NULL);
	if (mode)
		settings.mode = !strcmp(mode, "scientific") ? MODE_SCIENTIFIC : !strcmp(mode, "programmer") ? MODE_PROGRAMMER : MODE_BASIC;
	g_autofree char *angles = g_key_file_get_string(kf, "Calculator", "angles", NULL);
	if (angles)
		settings.degrees = strcmp(angles, "radians") != 0;
	gboolean b = g_key_file_get_boolean(kf, "Calculator", "paper-tape", &e);
	if (!e)
		settings.tape = b;
	g_clear_error(&e);
	b = g_key_file_get_boolean(kf, "Calculator", "thousands-separators", &e);
	if (!e)
		settings.seps = b;
	g_clear_error(&e);
	int n = g_key_file_get_integer(kf, "Calculator", "base", &e);
	if (!e && (n == 16 || n == 10 || n == 8))
		settings.base = n;
	g_clear_error(&e);
	n = g_key_file_get_integer(kf, "Calculator", "word-size", &e);
	if (!e && (n == 8 || n == 16 || n == 32 || n == 64))
		settings.bits = n;
	g_clear_error(&e);
	b = g_key_file_get_boolean(kf, "Calculator", "signed", &e);
	if (!e)
		settings.is_signed = b;
	g_clear_error(&e);
	n = g_key_file_get_integer(kf, "Calculator", "decimal-places", &e);
	if (!e && n >= -1 && n <= 15)
		settings.places = n;
	g_clear_error(&e);
}

static void settings_save(void)
{
	settings.mode = calc.mode;
	settings.degrees = calc.degrees;
	settings.seps = calc.seps;
	settings.base = calc.base;
	settings.bits = calc.bits;
	settings.is_signed = calc.is_signed;
	settings.places = calc.places;
	g_autofree char *file = settings_file();
	g_autofree char *dir = g_path_get_dirname(file);
	g_mkdir_with_parents(dir, 0700);
	g_autoptr(GKeyFile) kf = g_key_file_new();
	g_key_file_load_from_file(kf, file, G_KEY_FILE_KEEP_COMMENTS, NULL);
	static const char *const modes[MODE_COUNT] = {"basic", "scientific", "programmer"};
	g_key_file_set_string(kf, "Calculator", "mode", modes[settings.mode]);
	g_key_file_set_string(kf, "Calculator", "angles", settings.degrees ? "degrees" : "radians");
	g_key_file_set_boolean(kf, "Calculator", "paper-tape", settings.tape);
	g_key_file_set_boolean(kf, "Calculator", "thousands-separators", settings.seps);
	g_key_file_set_integer(kf, "Calculator", "base", settings.base);
	g_key_file_set_integer(kf, "Calculator", "word-size", settings.bits);
	g_key_file_set_boolean(kf, "Calculator", "signed", settings.is_signed);
	g_key_file_set_integer(kf, "Calculator", "decimal-places", settings.places);
	g_key_file_save_to_file(kf, file, NULL);
}

/* ---- Small things ---- */

static void add_class(GtkWidget *wd, const char *c)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(wd), c);
}

static void set_class(GtkWidget *wd, const char *c, gboolean on)
{
	GtkStyleContext *sc = gtk_widget_get_style_context(wd);
	if (on)
		gtk_style_context_add_class(sc, c);
	else
		gtk_style_context_remove_class(sc, c);
}

static void set_mode(int mode)
{
	if (mode == calc.mode)
		return;
	calc_set_mode(&calc, mode);
	build_mode();
	settings_save();
}

/* ---- The keys ---- */

static const KeyDef *def_of(GtkWidget *b)
{
	return g_object_get_data(G_OBJECT(b), "def");
}

/* What the key does now (2nd changes some). */
static void action_of(const KeyDef *k, int *kind, int *arg)
{
	gboolean second = calc.second && k->label2;
	*kind = second ? k->kind2 : k->kind;
	*arg = second ? k->arg2 : k->arg;
}

static void act(int kind, int arg)
{
	switch (kind) {
	case K_DIGIT: calc_digit(&calc, arg); break;
	case K_DIGITS: calc_digits(&calc, arg ? "FF" : "00"); break;
	case K_POINT: calc_point(&calc); break;
	case K_OP: calc_binary(&calc, arg); break;
	case K_EQUALS: calc_equals(&calc); break;
	case K_CLEAR: calc_clear(&calc); break;
	case K_CLEAR_ALL: calc_clear_all(&calc); break;
	case K_CLEAR_ENTRY: calc_clear_entry(&calc); break;
	case K_NEG: calc_negate(&calc); break;
	case K_PCT: calc_percent(&calc); break;
	case K_FN: calc_unary(&calc, arg); break;
	case K_CONST: calc_constant(&calc, arg); break;
	case K_MEM: calc_memory(&calc, arg); break;
	case K_OPEN: calc_open(&calc); break;
	case K_CLOSE: calc_close(&calc); break;
	case K_SECOND: calc.second = !calc.second; break;
	case K_RADDEG:
		calc.degrees = !calc.degrees;
		settings_save();
		break;
	case K_EE: calc_ee(&calc); break;
	case K_BACK: calc_backspace(&calc); break;
	}
	refresh();
}

static void on_key_clicked(GtkButton *b, gpointer data)
{
	(void)data;
	int kind, arg;
	action_of(def_of(GTK_WIDGET(b)), &kind, &arg);
	act(kind, arg);
}

static gboolean unflash(gpointer data)
{
	GtkWidget *b = data;
	gtk_widget_unset_state_flags(b, GTK_STATE_FLAG_ACTIVE);
	g_object_unref(b);
	return G_SOURCE_REMOVE;
}

/* A key typed on the keyboard: its button looks pressed for a moment. */
static void flash(int kind, int arg)
{
	if (!W || !W->keys)
		return;
	for (guint i = 0; i < W->keys->len; i++) {
		GtkWidget *b = W->keys->pdata[i];
		int k, a;
		action_of(def_of(b), &k, &a);
		if (k == kind && (a == arg || kind == K_EQUALS || kind == K_POINT || kind == K_BACK)) {
			gtk_widget_set_state_flags(b, GTK_STATE_FLAG_ACTIVE, FALSE);
			g_timeout_add(110, unflash, g_object_ref(b));
			return;
		}
	}
}

static GtkWidget *make_key(const KeyDef *k, int h)
{
	GtkWidget *b = gtk_button_new();
	GtkWidget *l = gtk_label_new(NULL);
	gtk_label_set_markup(GTK_LABEL(l), k->label);
	gtk_container_add(GTK_CONTAINER(b), l);
	add_class(b, "key");
	int style = k->style & ~S_SMALL;
	add_class(b, style == S_OP ? "op" : style == S_FN ? "fn" : "digit");
	if (k->style & S_SMALL)
		add_class(b, "small");
	gtk_widget_set_can_focus(b, FALSE);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_size_request(b, KEY_W * k->w + (k->w - 1), h * k->h + (k->h - 1));
	if (k->tip)
		gtk_widget_set_tooltip_markup(b, k->tip);
	g_object_set_data(G_OBJECT(b), "def", (gpointer)k);
	g_signal_connect(b, "clicked", G_CALLBACK(on_key_clicked), NULL);
	return b;
}

static void add_keys(GtkWidget *grid, const KeyDef *keys, int col0, int h)
{
	for (const KeyDef *k = keys; k->label; k++) {
		GtkWidget *b = make_key(k, h);
		gtk_grid_attach(GTK_GRID(grid), b, col0 + k->col, k->row, k->w, k->h);
		g_ptr_array_add(W->keys, b);
	}
}

/* ---- The display ---- */

static void ink(cairo_t *cr, guint rgb, double alpha)
{
	cairo_set_source_rgba(cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha);
}

static PangoLayout *text_layout(GtkWidget *wd, const char *text, const char *family, PangoWeight weight, double px)
{
	PangoLayout *l = gtk_widget_create_pango_layout(wd, text);
	PangoFontDescription *fd = pango_font_description_from_string(family);
	pango_font_description_set_weight(fd, weight);
	pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	return l;
}

/* The digits: thin (DejaVu Sans ExtraLight), right-aligned, smaller to fit. */
#define DIGITS_FONT "DejaVu Sans"

static gboolean draw_display(GtkWidget *wd, cairo_t *cr, gpointer data)
{
	(void)data;
	int w = gtk_widget_get_allocated_width(wd), h = gtk_widget_get_allocated_height(wd);
	ink(cr, 0x37393c, 1);
	cairo_paint(cr);
	g_autofree char *text = calc_display(&calc);
	gboolean prog = calc.mode == MODE_PROGRAMMER;
	double px = prog ? 36 : 50, room = w - 2 * 14;
	PangoLayout *l = text_layout(wd, text, DIGITS_FONT, PANGO_WEIGHT_ULTRALIGHT, px);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	if (lw > room) {
		px = MAX(12, floor(px * room / lw));
		g_object_unref(l);
		l = text_layout(wd, text, DIGITS_FONT, PANGO_WEIGHT_ULTRALIGHT, px);
		pango_layout_get_pixel_size(l, &lw, &lh);
	}
	double base = pango_layout_get_baseline(l) / (double)PANGO_SCALE;
	ink(cr, 0xffffff, 1);
	cairo_move_to(cr, w - 14 - lw, h - (prog ? 10 : 13) - base);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);

	/* Small notes at the top left: Rad, M (something in the memory), brackets open;
	 * in the Programmer, the number in the other bases. */
	GString *note = g_string_new("");
	if (prog) {
		guint64 v = calc_int_value(&calc);
		for (int i = 0; i < 3 && !calc.error; i++) {
			if (BASES[i] == calc.base)
				continue;
			g_autofree char *n = calc_int_format(&calc, v, BASES[i], TRUE);
			g_string_append_printf(note, "%s%s  %s", note->len ? "     " : "", BASES[i] == 16 ? "HEX" : BASES[i] == 10 ? "DEC" : "OCT", n);
		}
	} else {
		if (calc.mode == MODE_SCIENTIFIC && !calc.degrees)
			g_string_append(note, "Rad");
		if (calc.have_memory && calc.mode == MODE_SCIENTIFIC)
			g_string_append_printf(note, "%sM", note->len ? "   " : "");
	}
	int open = calc_open_brackets(&calc);
	if (open)
		g_string_append_printf(note, "%s%s", note->len ? "   " : "", open == 1 ? "( open" : "(( open");
	if (note->len) {
		PangoLayout *n = text_layout(wd, note->str, "Inter", PANGO_WEIGHT_NORMAL, 11);
		pango_layout_set_ellipsize(n, PANGO_ELLIPSIZE_END);
		pango_layout_set_width(n, (w - 24) * PANGO_SCALE);
		ink(cr, 0xa3a4a7, 1);
		cairo_move_to(cr, 12, 7);
		pango_cairo_show_layout(cr, n);
		g_object_unref(n);
	}
	g_string_free(note, TRUE);
	return TRUE;
}

static void copy_number(void)
{
	g_autofree char *t = calc_copy_text(&calc);
	if (!t) {
		gtk_widget_error_bell(GTK_WIDGET(W->win));
		return;
	}
	gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), t, -1);
}

static void on_paste_text(GtkClipboard *cb, const char *text, gpointer data)
{
	(void)cb;
	(void)data;
	if (!W)
		return;
	if (!calc_paste(&calc, text))
		gtk_widget_error_bell(GTK_WIDGET(W->win));
	refresh();
}

static void paste_number(void)
{
	gtk_clipboard_request_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), on_paste_text, NULL);
}

/* ---- The Programmer's bits: two rows of 32, a click flips one ---- */

static void bit_place(int w, int bit, double *x, double *y)
{
	int row = bit >= 32 ? 0 : 1, k = 31 - (bit % 32);      /* k: 0 at the left */
	double gw = (w - 24) / 8.0;
	*x = 12 + (k / 4) * gw + (k % 4) * (gw - 10) / 4 + 4;
	*y = 2 + row * 29;
}

static gboolean draw_bits(GtkWidget *wd, cairo_t *cr, gpointer data)
{
	(void)data;
	int w = gtk_widget_get_allocated_width(wd);
	ink(cr, 0x37393c, 1);
	cairo_paint(cr);
	guint64 v = calc.error ? 0 : calc_int_value(&calc);
	PangoLayout *one = text_layout(wd, "1", "Inter", PANGO_WEIGHT_MEDIUM, 13);
	PangoLayout *zero = text_layout(wd, "0", "Inter", PANGO_WEIGHT_NORMAL, 13);
	for (int bit = 63; bit >= 0; bit--) {
		double x, y;
		bit_place(w, bit, &x, &y);
		gboolean on = (v >> bit) & 1, used = bit < calc.bits;
		ink(cr, !used ? 0x5c5d60 : on ? 0xffffff : 0x9c9da0, 1);
		cairo_move_to(cr, x, y);
		pango_cairo_show_layout(cr, on && used ? one : zero);
	}
	g_object_unref(one);
	g_object_unref(zero);
	/* The bits' numbers under each row: 63, 47, 32 and 31, 15, 0. */
	static const int marks[6] = {63, 47, 32, 31, 15, 0};
	for (int i = 0; i < 6; i++) {
		double x, y;
		bit_place(w, marks[i], &x, &y);
		char n[4];
		g_snprintf(n, sizeof n, "%d", marks[i]);
		PangoLayout *l = text_layout(wd, n, "Inter", PANGO_WEIGHT_NORMAL, 9);
		ink(cr, marks[i] < calc.bits ? 0x8a8b8e : 0x55565a, 1);
		cairo_move_to(cr, x, y + 16);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	return TRUE;
}

static gboolean on_bits_click(GtkWidget *wd, GdkEventButton *e, gpointer data)
{
	(void)data;
	if (e->type != GDK_BUTTON_PRESS || e->button != 1)
		return FALSE;
	int w = gtk_widget_get_allocated_width(wd);
	for (int bit = 63; bit >= 0; bit--) {
		double x, y;
		bit_place(w, bit, &x, &y);
		if (e->x >= x - 4 && e->x < x + 11 && e->y >= y - 2 && e->y < y + 18) {
			if (bit < calc.bits) {
				calc_flip_bit(&calc, bit);
				refresh();
			}
			return TRUE;
		}
	}
	return TRUE;
}

/* ---- The Programmer's choices: base, word size, signed ---- */

static void on_base(GtkToggleButton *b, gpointer data)
{
	if (W->syncing || !gtk_toggle_button_get_active(b))
		return;
	calc_set_base(&calc, GPOINTER_TO_INT(data));
	settings_save();
	refresh();
}

static void on_bits(GtkToggleButton *b, gpointer data)
{
	if (W->syncing || !gtk_toggle_button_get_active(b))
		return;
	calc_set_bits(&calc, GPOINTER_TO_INT(data));
	settings_save();
	refresh();
}

static void on_signed(GtkToggleButton *b, gpointer data)
{
	(void)data;
	if (W->syncing)
		return;
	calc_set_signed(&calc, gtk_toggle_button_get_active(b));
	settings_save();
	refresh();
}

static GtkWidget *segment(GtkWidget *box, GSList **group, const char *label, const char *tip)
{
	GtkWidget *b = gtk_radio_button_new_with_label(*group, label);
	*group = gtk_radio_button_get_group(GTK_RADIO_BUTTON(b));
	gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(b), FALSE);
	gtk_widget_set_can_focus(b, FALSE);
	gtk_widget_set_focus_on_click(b, FALSE);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
	return b;
}

static GtkWidget *make_strip(void)
{
	GtkWidget *strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	add_class(strip, "strip");
	GtkWidget *bases = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(bases, "linked");
	GSList *g = NULL;
	static const char *const bname[3] = {"Hex", "Dec", "Oct"};
	static const char *const btip[3] = {"Hexadecimal, base 16", "Decimal, base 10", "Octal, base 8"};
	for (int i = 0; i < 3; i++) {
		W->b_base[i] = segment(bases, &g, bname[i], btip[i]);
		g_signal_connect(W->b_base[i], "toggled", G_CALLBACK(on_base), GINT_TO_POINTER(BASES[i]));
	}
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(words, "linked");
	g = NULL;
	for (int i = 0; i < 4; i++) {
		char n[8], tip[48];
		g_snprintf(n, sizeof n, "%d", WORDS[i]);
		g_snprintf(tip, sizeof tip, "Numbers of %d bits", WORDS[i]);
		W->b_bits[i] = segment(words, &g, n, tip);
		g_signal_connect(W->b_bits[i], "toggled", G_CALLBACK(on_bits), GINT_TO_POINTER(WORDS[i]));
	}
	W->b_signed = gtk_toggle_button_new_with_label("Signed");
	gtk_widget_set_can_focus(W->b_signed, FALSE);
	gtk_widget_set_focus_on_click(W->b_signed, FALSE);
	gtk_widget_set_tooltip_text(W->b_signed, "The top bit is the sign (two's complement)");
	g_signal_connect(W->b_signed, "toggled", G_CALLBACK(on_signed), NULL);
	GtkWidget *bits_label = gtk_label_new("bits");
	add_class(bits_label, "dim");
	gtk_box_pack_start(GTK_BOX(strip), bases, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(strip), W->b_signed, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(strip), bits_label, FALSE, FALSE, 0);
	gtk_box_pack_end(GTK_BOX(strip), words, FALSE, FALSE, 0);
	return strip;
}

/* ---- Keeping everything in step with the calculator ---- */

static void refresh(void)
{
	if (!W)
		return;
	W->syncing = TRUE;
	gboolean prog = calc.mode == MODE_PROGRAMMER;
	for (guint i = 0; W->keys && i < W->keys->len; i++) {
		GtkWidget *b = W->keys->pdata[i];
		const KeyDef *k = def_of(b);
		GtkWidget *l = gtk_bin_get_child(GTK_BIN(b));
		if (k->kind == K_CLEAR)
			gtk_label_set_text(GTK_LABEL(l), calc_shows_c(&calc) ? "C" : "AC");
		else if (k->kind == K_RADDEG)
			gtk_label_set_text(GTK_LABEL(l), calc.degrees ? "Rad" : "Deg");
		else if (k->label2)
			gtk_label_set_markup(GTK_LABEL(l), calc.second ? k->label2 : k->label);
		if (k->kind == K_SECOND)
			set_class(b, "on", calc.second);
		int kind, arg;
		action_of(k, &kind, &arg);
		set_class(b, "pending", kind == K_OP && arg == calc.pending_op && !calc.entering);
		if (prog && k->kind == K_DIGIT)
			gtk_widget_set_sensitive(b, k->arg < calc.base);
		if (k->kind == K_DIGITS)
			gtk_widget_set_sensitive(b, calc.base == 16);
	}
	if (prog) {
		for (int i = 0; i < 3; i++)
			gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(W->b_base[i]), BASES[i] == calc.base);
		for (int i = 0; i < 4; i++)
			gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(W->b_bits[i]), WORDS[i] == calc.bits);
		gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(W->b_signed), calc.is_signed);
	}
	menus_refresh();
	W->syncing = FALSE;
	gtk_widget_queue_draw(W->display);
	if (W->bits)
		gtk_widget_queue_draw(W->bits);
}

/* Bigger for another kind of calculator, the window grows to the right and down: back
 * onto the screen if that took it off. */
static gboolean keep_on_screen(gpointer data)
{
	(void)data;
	if (!W || !gtk_widget_get_realized(GTK_WIDGET(W->win)))
		return G_SOURCE_REMOVE;
	int x, y, w, h;
	gtk_window_get_position(W->win, &x, &y);
	gtk_window_get_size(W->win, &w, &h);
	GdkRectangle wa = {0, 0, 1024, 768};
	GdkMonitor *mon = gdk_display_get_monitor_at_window(gdk_display_get_default(), gtk_widget_get_window(GTK_WIDGET(W->win)));
	if (mon)
		gdk_monitor_get_workarea(mon, &wa);
	int nx = MAX(wa.x, MIN(x, wa.x + wa.width - w - 4));
	int ny = MAX(wa.y, MIN(y, wa.y + wa.height - h - 28));
	if (nx != x || ny != y)
		gtk_window_move(W->win, nx, ny);
	return G_SOURCE_REMOVE;
}

/* The keys, display and bits for the kind of calculator chosen. */
static void build_mode(void)
{
	if (W->grid)
		gtk_widget_destroy(W->grid);
	if (W->keys)
		g_ptr_array_set_size(W->keys, 0);
	else
		W->keys = g_ptr_array_new();
	gboolean prog = calc.mode == MODE_PROGRAMMER;
	W->grid = gtk_grid_new();
	add_class(W->grid, "keys");
	gtk_grid_set_row_spacing(GTK_GRID(W->grid), 1);
	gtk_grid_set_column_spacing(GTK_GRID(W->grid), 1);
	if (calc.mode == MODE_BASIC) {
		add_keys(W->grid, BASIC, 0, KEY_H);
	} else if (calc.mode == MODE_SCIENTIFIC) {
		add_keys(W->grid, SCIENTIFIC, 0, KEY_H);
		add_keys(W->grid, BASIC, 6, KEY_H);
	} else {
		add_keys(W->grid, PROGRAMMER, 0, PROG_KEY_H);
	}
	gtk_box_pack_end(GTK_BOX(W->box), W->grid, FALSE, FALSE, 0);
	gtk_widget_show_all(W->grid);
	gtk_widget_set_size_request(W->display, -1, prog ? PROG_DISPLAY_H : DISPLAY_H);
	gtk_widget_set_visible(W->bits, prog);
	gtk_widget_set_visible(W->strip, prog);
	refresh();
	/* Not resizable: the window takes the size of what's in it. */
	gtk_window_resize(W->win, 1, 1);
	g_timeout_add(150, keep_on_screen, NULL);
}

/* ---- Menus: the menu bar's (g4menu.h), each item an action ---- */

static const char *const mode_ids[MODE_COUNT] = {"basic", "scientific", "programmer"};

/* (the display's own menu, a right-click, and the keys) */
typedef void (*Cmd)(void);

static void on_item(GtkMenuItem *mi, gpointer data)
{
	(void)mi;
	((Cmd)data)();
}

static GtkWidget *item(GtkWidget *menu, const char *label, guint key, GdkModifierType mods, Cmd cmd)
{
	GtkWidget *i = gtk_menu_item_new_with_mnemonic(label);
	if (key)
		gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(i))), key, mods);
	if (cmd)
		g_signal_connect(i, "activate", G_CALLBACK(on_item), (gpointer)cmd);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), i);
	return i;
}

static void line(GtkWidget *menu)
{
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
}

static void cmd_close(void) { gtk_widget_destroy(GTK_WIDGET(W->win)); }
static void cmd_copy(void) { copy_number(); }
static void cmd_paste(void) { paste_number(); }

#define C GDK_CONTROL_MASK

static void act_save(GSimpleAction *a, GVariant *p, gpointer u) { (void)a; (void)p; (void)u; if (W) tape_save_as(W->win); }
static void act_print(GSimpleAction *a, GVariant *p, gpointer u) { (void)a; (void)p; (void)u; if (W) tape_print(W->win); }
static void act_close(GSimpleAction *a, GVariant *p, gpointer u) { (void)a; (void)p; (void)u; if (W) gtk_widget_destroy(GTK_WIDGET(W->win)); }
static void act_copy(GSimpleAction *a, GVariant *p, gpointer u) { (void)a; (void)p; (void)u; copy_number(); }
static void act_paste(GSimpleAction *a, GVariant *p, gpointer u) { (void)a; (void)p; (void)u; paste_number(); }
static void act_clear_tape(GSimpleAction *a, GVariant *p, gpointer u) { (void)a; (void)p; (void)u; tape_clear(); }
static void act_quit(GSimpleAction *a, GVariant *p, gpointer u) { (void)a; (void)p; (void)u; g_application_quit(G_APPLICATION(calc_app)); }

static void act_mode(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	for (int i = 0; i < MODE_COUNT; i++)
		if (!strcmp(g_variant_get_string(v, NULL), mode_ids[i]))
			set_mode(i);
}

static void act_seps(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	calc.seps = g_variant_get_boolean(v);
	settings_save();
	refresh();
}

/* As the Mac's: answers rounded to so many places (what's kept isn't rounded); "auto", or "0" to "15". */
static void act_places(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	const char *p = g_variant_get_string(v, NULL);
	calc.places = !strcmp(p, "auto") ? -1 : atoi(p);
	settings_save();
	refresh();
}

static void act_angles(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	calc.degrees = !strcmp(g_variant_get_string(v, NULL), "degrees");
	settings_save();
	refresh();
}

static void act_tape(GSimpleAction *a, GVariant *v, gpointer u)
{
	(void)a;
	(void)u;
	settings.tape = g_variant_get_boolean(v);
	if (W)
		tape_show(W->win, settings.tape);
	settings_save();
	refresh();
}

static void tape_hidden(void)
{
	settings.tape = FALSE;
	settings_save();
	if (W)
		refresh();
}

static void toggle_tape(void)
{
	settings.tape = !tape_visible();
	tape_show(W->win, settings.tape);
	settings_save();
	refresh();
}

static const GActionEntry actions[] = {
	{"save-tape", act_save, NULL, NULL, NULL, {0}}, {"print-tape", act_print, NULL, NULL, NULL, {0}},
	{"close", act_close, NULL, NULL, NULL, {0}}, {"copy", act_copy, NULL, NULL, NULL, {0}},
	{"paste", act_paste, NULL, NULL, NULL, {0}}, {"clear-tape", act_clear_tape, NULL, NULL, NULL, {0}},
	{"quit", act_quit, NULL, NULL, NULL, {0}},
	{"mode", NULL, "s", "'basic'", act_mode, {0}}, {"separators", NULL, NULL, "false", act_seps, {0}},
	{"places", NULL, "s", "'auto'", act_places, {0}}, {"angles", NULL, "s", "'degrees'", act_angles, {0}},
	{"tape", NULL, NULL, "false", act_tape, {0}},
};

static const G4Menu menu[] = {
	{"Calculator", NULL, NULL},
	{"Hide Calculator", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Calculator", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"Save Tape As…", "app.save-tape", "<Primary><Shift>s"}, {"Print Tape…", "app.print-tape", "<Primary>p"},
	{"-", NULL, NULL}, {"Close", "app.close", "<Primary>w"},
	{"Edit", NULL, NULL},
	{"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"}, {"-", NULL, NULL},
	{"Clear Tape", "app.clear-tape", NULL},
	{"View", NULL, NULL},
	{"Basic", "app.mode::basic", "<Primary>1"}, {"Scientific", "app.mode::scientific", "<Primary>2"},
	{"Programmer", "app.mode::programmer", "<Primary>3"}, {"-", NULL, NULL},
	{"Show Thousands Separators", "app.separators", NULL},
	{"{Decimal Places", NULL, NULL}, {"As Many as Needed", "app.places::auto", NULL}, {"-", NULL, NULL},
	{"0", "app.places::0", NULL}, {"1", "app.places::1", NULL}, {"2", "app.places::2", NULL},
	{"3", "app.places::3", NULL}, {"4", "app.places::4", NULL}, {"5", "app.places::5", NULL},
	{"6", "app.places::6", NULL}, {"7", "app.places::7", NULL}, {"8", "app.places::8", NULL},
	{"9", "app.places::9", NULL}, {"10", "app.places::10", NULL}, {"11", "app.places::11", NULL},
	{"12", "app.places::12", NULL}, {"13", "app.places::13", NULL}, {"14", "app.places::14", NULL},
	{"15", "app.places::15", NULL}, {"}", NULL, NULL},
	{"-", NULL, NULL}, {"Degrees", "app.angles::degrees", NULL}, {"Radians", "app.angles::radians", NULL},
	{"Window", NULL, NULL},
	{"Minimise", "app.minimise", "<Primary>m"}, {"Zoom", "app.zoom", NULL}, {"-", NULL, NULL},
	{"Show Paper Tape", "app.tape", "<Primary>t"},
};

static void set_state(const char *name, GVariant *v, gboolean enabled)
{
	GAction *a = g_action_map_lookup_action(G_ACTION_MAP(calc_app), name);
	if (!a)
		return;
	g_simple_action_set_state(G_SIMPLE_ACTION(a), v);
	g_simple_action_set_enabled(G_SIMPLE_ACTION(a), enabled);
}

/* The menus' ticks and what can be chosen, as the calculator is (refresh) */
static void menus_refresh(void)
{
	char places[8];
	g_snprintf(places, sizeof places, "%d", calc.places);
	set_state("mode", g_variant_new_string(mode_ids[calc.mode]), TRUE);
	set_state("separators", g_variant_new_boolean(calc.seps), TRUE);
	set_state("places", g_variant_new_string(calc.places < 0 ? "auto" : places), calc.mode != MODE_PROGRAMMER);
	set_state("angles", g_variant_new_string(calc.degrees ? "degrees" : "radians"), calc.mode == MODE_SCIENTIFIC);
	set_state("tape", g_variant_new_boolean(tape_visible()), TRUE);
}

static void menus_install(void)
{
	g_action_map_add_action_entries(G_ACTION_MAP(calc_app), actions, G_N_ELEMENTS(actions), NULL);
	g4_menus_set(calc_app, menu, G_N_ELEMENTS(menu));
}

static gboolean destroy_later(gpointer data)
{
	gtk_widget_destroy(data);
	return G_SOURCE_REMOVE;
}

static void on_menu_gone(GtkMenuShell *m, gpointer data)
{
	(void)data;
	g_idle_add(destroy_later, m);
}

static void on_context_mode(GtkMenuItem *mi, gpointer data)
{
	(void)mi;
	set_mode(GPOINTER_TO_INT(data));
}

static GtkWidget *context_menu(void)
{
	GtkWidget *m = gtk_menu_new();
	item(m, "Copy", GDK_KEY_c, C, cmd_copy);
	item(m, "Paste", GDK_KEY_v, C, cmd_paste);
	line(m);
	static const char *const names[MODE_COUNT] = {"Basic", "Scientific", "Programmer"};
	for (int i = 0; i < MODE_COUNT; i++) {
		GtkWidget *mi = gtk_check_menu_item_new_with_label(names[i]);
		gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(mi), TRUE);
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), calc.mode == i);
		gtk_accel_label_set_accel(GTK_ACCEL_LABEL(gtk_bin_get_child(GTK_BIN(mi))), GDK_KEY_1 + i, C);
		g_signal_connect(mi, "activate", G_CALLBACK(on_context_mode), GINT_TO_POINTER(i));
		gtk_menu_shell_append(GTK_MENU_SHELL(m), mi);
	}
	line(m);
	GtkWidget *t = item(m, tape_visible() ? "Hide Paper Tape" : "Show Paper Tape", GDK_KEY_t, C, toggle_tape);
	(void)t;
	gtk_widget_show_all(m);
	gtk_menu_attach_to_widget(GTK_MENU(m), GTK_WIDGET(W->win), NULL);
	g_signal_connect(m, "deactivate", G_CALLBACK(on_menu_gone), NULL);
	return m;
}

static gboolean on_display_click(GtkWidget *wd, GdkEventButton *e, gpointer data)
{
	(void)wd;
	(void)data;
	if (e->type == GDK_BUTTON_PRESS && e->button == 3) {
		gtk_menu_popup_at_pointer(GTK_MENU(context_menu()), (GdkEvent *)e);
		return TRUE;
	}
	return FALSE;
}

/* ---- The keyboard ---- */

static gboolean key_action(GdkEventKey *e, int *kind, int *arg)
{
	gboolean prog = calc.mode == MODE_PROGRAMMER, sci = calc.mode == MODE_SCIENTIFIC;
	guint kv = e->keyval;
	*arg = 0;
	if (kv >= GDK_KEY_0 && kv <= GDK_KEY_9) {
		*kind = K_DIGIT, *arg = kv - GDK_KEY_0;
		return TRUE;
	}
	if (kv >= GDK_KEY_KP_0 && kv <= GDK_KEY_KP_9) {
		*kind = K_DIGIT, *arg = kv - GDK_KEY_KP_0;
		return TRUE;
	}
	if (prog && calc.base == 16 && g_ascii_isxdigit(kv < 128 ? (int)kv : 0)) {
		*kind = K_DIGIT, *arg = g_ascii_xdigit_value((char)kv);
		return TRUE;
	}
	switch (kv) {
	case GDK_KEY_period: case GDK_KEY_comma: case GDK_KEY_KP_Decimal: case GDK_KEY_KP_Separator:
		*kind = K_POINT; return !prog;
	case GDK_KEY_plus: case GDK_KEY_KP_Add: *kind = K_OP, *arg = OP_ADD; return TRUE;
	case GDK_KEY_minus: case GDK_KEY_KP_Subtract: *kind = K_OP, *arg = OP_SUB; return TRUE;
	case GDK_KEY_asterisk: case GDK_KEY_KP_Multiply: case GDK_KEY_x: case GDK_KEY_X: case GDK_KEY_multiply:
		*kind = K_OP, *arg = OP_MUL; return TRUE;
	case GDK_KEY_slash: case GDK_KEY_KP_Divide: case GDK_KEY_division:
		*kind = K_OP, *arg = OP_DIV; return TRUE;
	case GDK_KEY_equal: case GDK_KEY_Return: case GDK_KEY_KP_Enter: case GDK_KEY_ISO_Enter:
		*kind = K_EQUALS; return TRUE;
	case GDK_KEY_BackSpace: case GDK_KEY_Delete: case GDK_KEY_KP_Delete:
		*kind = K_BACK; return TRUE;
	case GDK_KEY_Escape: case GDK_KEY_Clear: case GDK_KEY_c: case GDK_KEY_C:
		*kind = prog ? K_CLEAR_ALL : K_CLEAR; return TRUE;
	case GDK_KEY_percent:
		if (prog)
			*kind = K_OP, *arg = OP_MOD;
		else
			*kind = K_PCT;
		return TRUE;
	case GDK_KEY_asciicircum:
		if (prog) { *kind = K_OP, *arg = OP_XOR; return TRUE; }
		*kind = K_OP, *arg = OP_POW; return sci;
	case GDK_KEY_parenleft: *kind = K_OPEN; return sci || prog;
	case GDK_KEY_parenright: *kind = K_CLOSE; return sci || prog;
	case GDK_KEY_n: case GDK_KEY_N: case GDK_KEY_F9: *kind = K_NEG; return TRUE;
	case GDK_KEY_exclam: *kind = K_FN, *arg = F_FACT; return sci;
	case GDK_KEY_e: case GDK_KEY_E: *kind = K_EE; return sci;
	case GDK_KEY_p: case GDK_KEY_P: *kind = K_CONST, *arg = CONST_PI; return sci;
	case GDK_KEY_s: *kind = K_FN, *arg = F_SIN; return sci;
	case GDK_KEY_l: *kind = K_FN, *arg = F_LN; return sci;
	case GDK_KEY_r: *kind = K_FN, *arg = F_RECIP; return sci;
	case GDK_KEY_q: *kind = K_FN, *arg = F_SQRT; return sci;
	case GDK_KEY_ampersand: *kind = K_OP, *arg = OP_AND; return prog;
	case GDK_KEY_bar: *kind = K_OP, *arg = OP_OR; return prog;
	case GDK_KEY_asciitilde: *kind = K_FN, *arg = F_NOT; return prog;
	case GDK_KEY_less: *kind = K_OP, *arg = OP_SHL; return prog;
	case GDK_KEY_greater: *kind = K_OP, *arg = OP_SHR; return prog;
	}
	return FALSE;
}

static gboolean on_key(GtkWidget *wd, GdkEventKey *e, gpointer data)
{
	(void)wd;
	(void)data;
	if (e->state & CMD_MASK) {
		guint k = gdk_keyval_to_lower(e->keyval);
		gboolean shift = e->state & GDK_SHIFT_MASK;
		switch (k) {
		case GDK_KEY_c: copy_number(); return TRUE;
		case GDK_KEY_v: paste_number(); return TRUE;
		case GDK_KEY_t: toggle_tape(); return TRUE;
		case GDK_KEY_p: tape_print(W->win); return TRUE;
		case GDK_KEY_s: if (shift) { tape_save_as(W->win); return TRUE; } return FALSE;
		case GDK_KEY_w: cmd_close(); return TRUE;
		case GDK_KEY_q: g_application_quit(G_APPLICATION(calc_app)); return TRUE;
		case GDK_KEY_1: case GDK_KEY_2: case GDK_KEY_3:
			set_mode(k - GDK_KEY_1);
			return TRUE;
		}
		return FALSE;
	}
	if (e->state & GDK_MOD1_MASK)
		return FALSE;                   /* Alt: the menus' letters */
	int kind, arg;
	if (!key_action(e, &kind, &arg))
		return FALSE;
	flash(kind, arg);
	act(kind, arg);
	return TRUE;
}

/* ---- Tests: G4_CALCULATOR_TEST="keys:2+3= tape save:/tmp/t.txt pdf:/tmp/t.pdf mode:1 quit" ---- */

static gboolean test_step(gpointer data)
{
	(void)data;
	if (!W || !W->test || !W->test[W->test_i]) {
		if (W)
			W->test_id = 0;
		return G_SOURCE_REMOVE;
	}
	const char *c = W->test[W->test_i++];
	g_printerr("g4-calculator: test: %s\n", c);
	if (g_str_has_prefix(c, "keys:")) {
		calc_feed(&calc, c + 5);
		refresh();
	} else if (g_str_has_prefix(c, "mode:")) {
		set_mode(atoi(c + 5));
	} else if (!strcmp(c, "tape")) {
		toggle_tape();
	} else if (g_str_has_prefix(c, "save:")) {
		GError *err = NULL;
		if (!tape_save_to(c + 5, &err))
			g_printerr("g4-calculator: test: saving failed: %s\n", err->message);
		g_clear_error(&err);
	} else if (g_str_has_prefix(c, "pdf:")) {
		g_printerr("g4-calculator: test: pdf %s\n", tape_export_pdf(c + 4) ? "written" : "failed");
	} else if (g_str_has_prefix(c, "menu:")) {
		GtkWidget *bar = g4_menu_bar_in(W ? W->win : NULL);
		GList *tops = bar ? gtk_container_get_children(GTK_CONTAINER(bar)) : NULL;
		GtkWidget *top = g_list_nth_data(tops, atoi(c + 5));
		if (top)
			gtk_menu_shell_select_item(GTK_MENU_SHELL(bar), top);
		g_list_free(tops);
	} else if (!strcmp(c, "nomenu")) {
		if (g4_menu_bar_in(W ? W->win : NULL))
			gtk_menu_shell_deactivate(GTK_MENU_SHELL(g4_menu_bar_in(W ? W->win : NULL)));
	} else if (!strcmp(c, "display")) {
		g_autofree char *d = calc_display(&calc);
		g_printerr("g4-calculator: test: display %s\n", d);
	} else if (!strcmp(c, "quit")) {
		gtk_widget_destroy(GTK_WIDGET(W->win));
	}
	return G_SOURCE_CONTINUE;
}

/* ---- The window ---- */

static void on_destroy(GtkWidget *wd, gpointer data)
{
	(void)wd;
	(void)data;
	if (W->test_id)
		g_source_remove(W->test_id);
	g_strfreev(W->test);
	if (W->keys)
		g_ptr_array_free(W->keys, TRUE);
	g_free(W);
	W = NULL;
	tape_show(NULL, FALSE);
}

/* g4-wm draws the title bar dark and without the title, so the display runs up behind the traffic
 * lights, as the reference's Calculator (Light and Dark alike). */
static void on_realize_dark(GtkWidget *w, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(w), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"dark", 4);
}

static void window_new(void)
{
	W = g_new0(Win, 1);
	GtkWidget *win = gtk_application_window_new(calc_app);
	W->win = GTK_WINDOW(win);
	add_class(win, "g4calc");
	gtk_window_set_icon_name(W->win, "g4-calculator");
	gtk_window_set_title(W->win, "Calculator");
	gtk_window_set_resizable(W->win, FALSE);
	g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
	g_signal_connect(win, "realize", G_CALLBACK(on_realize_dark), NULL);

	W->box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), W->box);
	W->display = gtk_drawing_area_new();
	gtk_widget_add_events(W->display, GDK_BUTTON_PRESS_MASK);
	g_signal_connect(W->display, "draw", G_CALLBACK(draw_display), NULL);
	g_signal_connect(W->display, "button-press-event", G_CALLBACK(on_display_click), NULL);
	gtk_box_pack_start(GTK_BOX(W->box), W->display, FALSE, FALSE, 0);
	W->bits = gtk_drawing_area_new();
	gtk_widget_set_size_request(W->bits, -1, BITS_H);
	gtk_widget_add_events(W->bits, GDK_BUTTON_PRESS_MASK);
	gtk_widget_set_tooltip_text(W->bits, "Click a bit to flip it");
	g_signal_connect(W->bits, "draw", G_CALLBACK(draw_bits), NULL);
	g_signal_connect(W->bits, "button-press-event", G_CALLBACK(on_bits_click), NULL);
	gtk_box_pack_start(GTK_BOX(W->box), W->bits, FALSE, FALSE, 0);
	W->strip = make_strip();
	gtk_box_pack_start(GTK_BOX(W->box), W->strip, FALSE, FALSE, 0);
	gtk_widget_show_all(W->box);
	build_mode();
	gtk_widget_show(win);
	if (settings.tape)
		tape_show(W->win, TRUE);
	refresh();

	const char *t = g_getenv("G4_CALCULATOR_TEST");
	if (t && *t) {
		W->test = g_strsplit(t, " ", -1);
		W->test_id = g_timeout_add(700, test_step, NULL);
	}
}

void calc_window_set_mode(int mode)
{
	if (W)
		set_mode(mode);
}

void calc_window_present(void)
{
	if (!W)
		window_new();
	gtk_window_present(W->win);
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

static const char CSS[] =
	"window.g4calc { background: #37393c; }"
	".g4calc menubar { background: #37393c; border: none; box-shadow: none; padding: 1px 6px 0; min-height: 0; }"
	".g4calc menubar > menuitem { color: #c4c5c8; padding: 2px 8px; border-radius: 4px; font-family: Inter; font-size: 12px; }"
	".g4calc menubar > menuitem > label { color: #c4c5c8; }"
	".g4calc menubar > menuitem:hover { background: rgba(255,255,255,.13); }"
	".g4calc menubar > menuitem:hover > label { color: #ffffff; }"
	".g4calc button.key { border: none; border-radius: 0; box-shadow: none; padding: 0; margin: 0; outline: none;"
	"  background: #68696b; background-image: none; color: #f2f2f3; font-family: Inter; font-size: 21px; min-height: 0; min-width: 0; }"
	".g4calc button.key label { color: inherit; }"
	".g4calc button.key:hover { background: #6e6f71; }"
	".g4calc button.key:active { background: #8f9092; }"
	".g4calc button.key.fn { background: #4a4c4e; font-size: 19px; }"
	".g4calc button.key.fn:hover { background: #505255; }"
	".g4calc button.key.fn:active, .g4calc button.key.fn.on { background: #75777a; }"
	".g4calc button.key.small { font-size: 14px; }"
	".g4calc button.key.op { background: #f3a33b; color: #ffffff; font-size: 25px; }"
	".g4calc button.key.op:hover { background: #f5ac4b; }"
	".g4calc button.key.op:active { background: #f8c47f; }"
	".g4calc button.key.op.pending { background: #f4f4f5; color: #f3a33b; }"
	".g4calc button.key.op.small { font-size: 14px; }"
	".g4calc button.key:disabled { background: #68696b; }"
	".g4calc button.key.fn:disabled { background: #4a4c4e; }"
	".g4calc button.key:disabled label { color: #8b8c8f; }"
	".g4calc .strip { padding: 2px 10px 8px; }"
	".g4calc .strip button { background: #4a4c4e; background-image: none; color: #d3d4d6; border: 1px solid #2b2d2f; border-radius: 5px;"
	"  box-shadow: none; padding: 1px 9px; min-height: 18px; font-family: Inter; font-size: 11px; outline: none; }"
	".g4calc .strip button label { color: inherit; }"
	".g4calc .strip button:hover { background: #55575a; }"
	".g4calc .strip button:checked { background: #8f9092; color: #ffffff; }"
	".g4calc .strip .linked button { border-radius: 0; border-right-width: 0; }"
	".g4calc .strip .linked button:first-child { border-radius: 5px 0 0 5px; }"
	".g4calc .strip .linked button:last-child { border-radius: 0 5px 5px 0; border-right-width: 1px; }"
	".g4calc .strip .dim { color: #8b8c8f; font-family: Inter; font-size: 11px; }"
	"window.g4tape { background: @g4_window; }"
	".g4tape textview, .g4tape textview text { background: @g4_content; color: @g4_text; font-family: Inter; font-size: 13px; }"
	".g4tape .bottom { padding: 6px 8px; border-top: 1px solid @g4_separator; }"
	".g4tape .bottom button { padding: 2px 10px; }";

void calc_startup(void)
{
	settings_load();
	calc_init(&calc);
	calc.mode = settings.mode;
	calc.degrees = settings.degrees;
	calc.seps = settings.seps;
	calc.base = settings.base;
	calc.bits = settings.bits;
	calc.is_signed = settings.is_signed;
	calc.places = settings.places;
	calc.tape = tape_add;
	tape_set_on_hide(tape_hidden);
	menus_install();
	g4_colour_fallback();
	css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
						  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
}
