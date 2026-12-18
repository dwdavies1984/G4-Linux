/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Calculator: G4 Linux's calculator, after the Mac's.
 *
 * Three kinds of calculator in one window: Basic, Scientific and Programmer, with a
 * paper tape that keeps each sum, and can be printed or saved.
 *
 * Sums are done in decimal (GCC's _Decimal128, 34 digits), as a person does them on
 * paper, so 0.1 + 0.2 is 0.3 and not 0.30000000000000004. Sines, logarithms and the
 * like have no decimal library: they are worked out in long double and rounded to 18
 * digits on the way back, so sin 30° is 0.5 exactly. The Programmer calculator
 * works in whole numbers of 8, 16, 32 or 64 bits.
 *
 *   number.c   decimal numbers: reading, rounding, showing, and the functions
 *   engine.c   the calculator itself: what each key does (no GTK: --self-test runs it)
 *   window.c   the window: the display, the keys, the bits, menus and keyboard
 *   tape.c     the paper tape's window, printing and saving it
 *   main.c     starting, and the one Calculator that every later g4-calculator finds */
#pragma once

#include <gtk/gtk.h>

#define CALC_APP_ID "org.g4linux.Calculator"
#define CALC_VERSION "1.0"

/* ---- Decimal numbers: number.c ---- */

typedef _Decimal128 Dec;

#define DEC_PI 3.141592653589793238462643383279503DL
#define DEC_E 2.718281828459045235360287471352662DL

Dec dec_nan(void);
Dec dec_inf(void);
gboolean dec_is_nan(Dec x);
gboolean dec_is_inf(Dec x);
Dec dec_pow10(int n);                      /* exactly */
gboolean dec_is_integer(Dec x);
Dec dec_trunc(Dec x);                      /* towards zero */
Dec dec_from_ld(long double x);            /* rounded to 18 significant digits */
gboolean dec_parse(const char *s, Dec *out);
/* As the display shows it: at most 16 significant digits (whole numbers up to 20),
 * "e" for the very big and very small, thousands separators if SEPS. */
char *dec_format(Dec x, gboolean seps);
/* With exactly PLACES digits after the point (-1: as dec_format). */
char *dec_format_places(Dec x, gboolean seps, int places);
/* Plainly, for copying: no separators. */
char *dec_plain(Dec x);
Dec dec_powi(Dec x, long n);
Dec dec_round_sig(Dec x, int sig);

/* ---- The calculator: engine.c ---- */

enum { MODE_BASIC, MODE_SCIENTIFIC, MODE_PROGRAMMER, MODE_COUNT };

/* Operations between two numbers. */
enum {
	OP_NONE, OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_POW, OP_YPOWX, OP_ROOT, OP_LOGY,
	OP_MOD, OP_AND, OP_OR, OP_XOR, OP_NOR, OP_SHL, OP_SHR, OP_PAREN, OP_COUNT
};

/* Operations on the number shown. */
enum {
	F_SQUARE, F_CUBE, F_EXP, F_TENX, F_TWOX, F_RECIP, F_SQRT, F_CBRT, F_LN, F_LOG10, F_LOG2,
	F_FACT, F_SIN, F_COS, F_TAN, F_ASIN, F_ACOS, F_ATAN, F_SINH, F_COSH, F_TANH,
	F_ASINH, F_ACOSH, F_ATANH,
	F_NOT, F_TWOS, F_SHL1, F_SHR1, F_ROL, F_ROR, F_BYTEFLIP, F_WORDFLIP, F_COUNT
};

enum { MEM_CLEAR, MEM_ADD, MEM_SUB, MEM_RECALL };
enum { CONST_PI, CONST_E, CONST_RAND };

typedef struct {
	Dec v;                      /* the number on the left */
	guint64 iv;                 /* the same, in the Programmer calculator */
	int op;                     /* OP_PAREN: an open bracket */
	gsize expr_len;             /* the tape's text up to before the operation's sign */
} Pending;

#define CALC_DEPTH 64
#define CALC_DIGITS 16          /* the most digits that can be typed */

typedef struct {
	int mode;
	int base;                   /* Programmer: 16, 10 or 8 */
	int bits;                   /* Programmer: 8, 16, 32 or 64 */
	gboolean is_signed;         /* Programmer: the top bit is the sign */
	gboolean degrees;           /* Scientific: angles in degrees (else radians) */
	gboolean second;            /* Scientific: 2nd is down */
	gboolean seps;              /* thousands separators */
	int places;                 /* digits after the point shown; -1: as many as there are */

	char entry[96];             /* what is being typed */
	gboolean entering;
	int error;                  /* 0, or ERR_NAN or ERR_ERROR */
	Dec x;                      /* the number shown, when not typing */
	guint64 ix;
	Pending stack[CALC_DEPTH];
	int depth;
	int pending_op;             /* the operation just chosen: its key is lit */
	int last_op;                /* = again does this again */
	Dec last_y;
	guint64 last_iy;
	Dec memory;
	gboolean have_memory;

	GString *expr;              /* the tape: the sum so far */
	char *cur;                  /* the tape: the number now ("" once it's in expr) */
	gssize group;               /* where the bracket just closed began in expr, or -1 */
	gboolean fresh;             /* just after =: a digit starts a new sum */
	void (*tape)(const char *line, gpointer data);
	gpointer tape_data;
} Calc;

enum { ERR_NONE, ERR_NAN, ERR_ERROR };

void calc_init(Calc *c);
void calc_digit(Calc *c, int d);           /* 0-15 */
void calc_digits(Calc *c, const char *s);  /* FF, 00 */
void calc_point(Calc *c);
void calc_ee(Calc *c);
void calc_backspace(Calc *c);
void calc_binary(Calc *c, int op);
void calc_equals(Calc *c);
void calc_unary(Calc *c, int fn);
void calc_percent(Calc *c);
void calc_negate(Calc *c);
void calc_open(Calc *c);
void calc_close(Calc *c);
void calc_clear(Calc *c);                  /* C, then AC */
void calc_clear_all(Calc *c);
void calc_clear_entry(Calc *c);
gboolean calc_shows_c(Calc *c);            /* the key says C (else AC) */
void calc_memory(Calc *c, int what);
void calc_constant(Calc *c, int which);
void calc_set_mode(Calc *c, int mode);
void calc_set_base(Calc *c, int base);
void calc_set_bits(Calc *c, int bits);
void calc_set_signed(Calc *c, gboolean on);
void calc_flip_bit(Calc *c, int bit);
gboolean calc_paste(Calc *c, const char *text);
int calc_open_brackets(Calc *c);

char *calc_display(Calc *c);               /* the display's text */
char *calc_copy_text(Calc *c);             /* the number, plainly */
guint64 calc_int_value(Calc *c);           /* Programmer: the number shown */
char *calc_int_format(Calc *c, guint64 v, int base, gboolean group);
guint64 calc_mask(Calc *c);
const char *calc_op_sign(int op);
int calc_self_test(void);
void calc_feed(Calc *c, const char *keys);  /* keys as letters, for tests */

/* ---- The window: window.c ---- */

extern GtkApplication *calc_app;
void calc_window_present(void);
void calc_window_set_mode(int mode);
void calc_startup(void);

/* ---- The paper tape: tape.c ---- */

void tape_add(const char *line, gpointer data);
void tape_clear(void);
void tape_show(GtkWindow *beside, gboolean on);
gboolean tape_visible(void);
void tape_save_as(GtkWindow *parent);
void tape_print(GtkWindow *parent);
gboolean tape_save_to(const char *path, GError **error);
gboolean tape_export_pdf(const char *path);
void tape_set_on_hide(void (*fn)(void));
const char *tape_text(void);
