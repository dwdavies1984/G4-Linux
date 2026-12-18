/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The calculator itself: what each key does, with no window. The window (window.c) and
 * the self-test (--self-test, at the end) both work it through these functions.
 *
 * Sums follow the usual order (2 + 3 × 4 is 14), as the Mac's Calculator does: each
 * operation waits on a stack with the number to its left until one of lower rank, a
 * closing bracket or = comes, and the display shows the sum so far. = again repeats
 * the last operation (2 + 3 = = is 8). */
#include "calculator.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Each operation's rank: the higher are done first. */
static const int RANK[OP_COUNT] = {
	[OP_OR] = 1, [OP_NOR] = 1, [OP_XOR] = 2, [OP_AND] = 3, [OP_SHL] = 4, [OP_SHR] = 4,
	[OP_ADD] = 5, [OP_SUB] = 5, [OP_MUL] = 6, [OP_DIV] = 6, [OP_MOD] = 6,
	[OP_POW] = 7, [OP_YPOWX] = 7, [OP_ROOT] = 7, [OP_LOGY] = 7,
};

const char *calc_op_sign(int op)
{
	static const char *const sign[OP_COUNT] = {
		[OP_ADD] = "+", [OP_SUB] = "−", [OP_MUL] = "×", [OP_DIV] = "÷", [OP_POW] = "^",
		[OP_YPOWX] = "yˣ", [OP_ROOT] = "ʸ√", [OP_LOGY] = "log base", [OP_MOD] = "mod",
		[OP_AND] = "AND", [OP_OR] = "OR", [OP_XOR] = "XOR", [OP_NOR] = "NOR",
		[OP_SHL] = "<<", [OP_SHR] = ">>",
	};
	return op > OP_NONE && op < OP_COUNT && sign[op] ? sign[op] : "?";
}

static gboolean prog(Calc *c)
{
	return c->mode == MODE_PROGRAMMER;
}

guint64 calc_mask(Calc *c)
{
	return c->bits >= 64 ? ~(guint64)0 : ((guint64)1 << c->bits) - 1;
}

/* V as a signed number of the word size. */
static gint64 signed_of(Calc *c, guint64 v)
{
	if (c->bits < 64 && (v & ((guint64)1 << (c->bits - 1))))
		v |= ~calc_mask(c);
	return (gint64)v;
}

static void set_cur(Calc *c, char *text)
{
	g_free(c->cur);
	c->cur = text ? text : g_strdup("");
	c->group = -1;
}

/* ---- Showing numbers ---- */

char *calc_int_format(Calc *c, guint64 v, int base, gboolean group)
{
	v &= calc_mask(c);
	char d[80];
	gboolean neg = FALSE;
	if (base == 10 && c->is_signed && signed_of(c, v) < 0) {
		neg = TRUE;
		v = -(guint64)signed_of(c, v);
	}
	int n = 0;
	do {
		int k = v % base;
		d[n++] = k < 10 ? '0' + k : 'A' + k - 10;
		v /= base;
	} while (v);
	GString *s = g_string_new(neg ? "-" : "");
	int every = base == 16 ? 4 : base == 10 ? 3 : 0;
	for (int i = n - 1; i >= 0; i--) {
		g_string_append_c(s, d[i]);
		if (group && every && i > 0 && i % every == 0)
			g_string_append_c(s, base == 16 ? ' ' : ',');
	}
	return g_string_free(s, FALSE);
}

/* What is being typed, with separators put in. */
static char *entry_display(Calc *c)
{
	const char *e = c->entry[0] ? c->entry : "0";
	if (prog(c)) {
		GString *s = g_string_new("");
		int n = strlen(e), every = c->base == 16 ? 4 : c->base == 10 ? 3 : 0;
		for (int i = 0; i < n; i++) {
			if (c->seps && every && i > 0 && (n - i) % every == 0)
				g_string_append_c(s, c->base == 16 ? ' ' : ',');
			g_string_append_c(s, e[i]);
		}
		return g_string_free(s, FALSE);
	}
	GString *s = g_string_new("");
	if (*e == '-')
		g_string_append_c(s, *e++);
	int whole = strcspn(e, ".e");
	for (int i = 0; i < whole; i++) {
		if (c->seps && i > 0 && (whole - i) % 3 == 0)
			g_string_append_c(s, ',');
		g_string_append_c(s, e[i]);
	}
	g_string_append(s, e + whole);
	return g_string_free(s, FALSE);
}

/* A decimal number as shown: with the Decimal Places chosen, if any. */
static char *show(Calc *c, Dec v, gboolean seps)
{
	return dec_format_places(v, seps, c->places);
}

/* A number for the tape: 0x for hexadecimal, 0o for octal. */
static char *int_text(Calc *c, guint64 v)
{
	g_autofree char *n = calc_int_format(c, v, c->base, FALSE);
	return g_strdup_printf("%s%s", c->base == 16 ? "0x" : c->base == 8 ? "0o" : "", n);
}

static char *value_text(Calc *c)
{
	return prog(c) ? int_text(c, c->ix) : show(c, c->x, c->seps);
}

char *calc_display(Calc *c)
{
	if (c->error)
		return g_strdup(c->error == ERR_NAN ? "Not a number" : "Error");
	if (c->entering)
		return entry_display(c);
	return prog(c) ? calc_int_format(c, c->ix, c->base, c->seps) : show(c, c->x, c->seps);
}

char *calc_copy_text(Calc *c)
{
	if (c->error)
		return NULL;
	if (prog(c)) {
		guint64 v = calc_int_value(c);
		return calc_int_format(c, v, c->base, FALSE);
	}
	if (c->entering) {
		Dec v = 0;
		dec_parse(c->entry, &v);
		return dec_plain(v);
	}
	return c->places >= 0 ? show(c, c->x, FALSE) : dec_plain(c->x);   /* what's shown */
}

guint64 calc_int_value(Calc *c)
{
	if (c->entering)
		return g_ascii_strtoull(c->entry[0] ? c->entry : "0", NULL, c->base) & calc_mask(c);
	return c->ix & calc_mask(c);
}

/* ---- Typing a number ---- */

static void check_error(Calc *c)
{
	if (prog(c))
		return;
	if (dec_is_nan(c->x))
		c->error = ERR_NAN;
	else if (dec_is_inf(c->x))
		c->error = ERR_ERROR;
}

/* The number being typed becomes the number. */
static void commit(Calc *c)
{
	if (!c->entering)
		return;
	if (prog(c)) {
		c->ix = calc_int_value(c);
		c->entering = FALSE;
		set_cur(c, int_text(c, c->ix));
	} else {
		Dec v = 0;
		if (!dec_parse(c->entry[0] ? c->entry : "0", &v))
			v = 0;
		c->x = v;
		c->entering = FALSE;
		set_cur(c, entry_display(c));
		check_error(c);
	}
}

static void new_sum_if_done(Calc *c)
{
	if (c->fresh) {
		g_string_truncate(c->expr, 0);
		c->fresh = FALSE;
	}
}

static void start_entry(Calc *c)
{
	if (c->error)
		calc_clear_all(c);
	if (c->entering)
		return;
	new_sum_if_done(c);
	c->entering = TRUE;
	strcpy(c->entry, "0");
	c->pending_op = OP_NONE;
}

static int typed_digits(const char *e)
{
	int n = 0;
	for (; *e && *e != 'e'; e++)
		n += g_ascii_isxdigit(*e) != 0;
	return n;
}

void calc_digit(Calc *c, int d)
{
	if (d < 0 || d >= (prog(c) ? c->base : 10))
		return;
	start_entry(c);
	char ch = d < 10 ? '0' + d : 'A' + d - 10;
	size_t len = strlen(c->entry);
	if (prog(c)) {
		guint64 v = g_ascii_strtoull(c->entry, NULL, c->base);
		guint64 mask = calc_mask(c);
		if (v > (mask - d) / c->base)
			return;                 /* it would not fit the word */
		if (!strcmp(c->entry, "0"))
			len = 0;
		c->entry[len] = ch;
		c->entry[len + 1] = 0;
		return;
	}
	char *e = strchr(c->entry, 'e');
	if (e) {
		const char *x = e + 1 + (e[1] == '-');
		if (strlen(x) >= 4)
			return;
		if (!strcmp(x, "0"))
			len--;
	} else {
		if (typed_digits(c->entry) >= CALC_DIGITS)
			return;
		if (!strcmp(c->entry, "0"))
			len = 0;
		else if (!strcmp(c->entry, "-0"))
			len = 1;
	}
	if (len + 2 >= sizeof c->entry)
		return;
	c->entry[len] = ch;
	c->entry[len + 1] = 0;
}

void calc_digits(Calc *c, const char *s)
{
	for (; *s; s++)
		calc_digit(c, g_ascii_xdigit_value(*s));
}

void calc_point(Calc *c)
{
	if (prog(c))
		return;
	start_entry(c);
	if (strchr(c->entry, '.') || strchr(c->entry, 'e'))
		return;
	strcat(c->entry, ".");
}

void calc_ee(Calc *c)
{
	if (prog(c) || c->error)
		return;
	if (!c->entering) {
		g_autofree char *p = dec_plain(c->x);
		if (strchr(p, 'e') || strlen(p) > 40)
			return;
		start_entry(c);
		g_strlcpy(c->entry, p, sizeof c->entry);
	}
	if (strchr(c->entry, 'e'))
		return;
	strcat(c->entry, "e0");
}

void calc_backspace(Calc *c)
{
	if (!c->entering || c->error)
		return;
	char *e = strchr(c->entry, 'e');
	if (e) {
		char *x = e + 1 + (e[1] == '-');
		size_t n = strlen(x);
		if (n > 1)
			x[n - 1] = 0;           /* a digit of the exponent */
		else if (strcmp(x, "0"))
			*x = '0';               /* its last digit: back to 0 */
		else
			*e = 0;                 /* then the exponent goes */
		return;
	}
	size_t len = strlen(c->entry);
	if (len)
		c->entry[--len] = 0;
	if (!c->entry[0] || !strcmp(c->entry, "-"))
		strcpy(c->entry, "0");
}

/* ---- Working ---- */

static Dec power(Dec x, Dec y)
{
	if (dec_is_integer(y) && y <= 1000000 && y >= -1000000)
		return dec_powi(x, (long)y);
	if (x < 0)
		return dec_nan();
	return dec_from_ld(powl((long double)x, (long double)y));
}

/* The Yth root of X. */
static Dec root(Dec x, Dec y)
{
	if (y == 0)
		return dec_nan();
	if (y == 2)
		return x < 0 ? dec_nan() : dec_from_ld(sqrtl((long double)x));
	if (y == 3)
		return dec_from_ld(cbrtl((long double)x));
	if (x < 0) {
		if (!dec_is_integer(y) || dec_is_integer(y / 2))
			return dec_nan();
		return -dec_from_ld(powl(-(long double)x, 1.0L / (long double)y));
	}
	return dec_from_ld(powl((long double)x, 1.0L / (long double)y));
}

static Dec logarithm(Dec x, Dec base)
{
	if (x <= 0 || base <= 0 || base == 1)
		return x == 0 ? -dec_inf() : dec_nan();
	return dec_from_ld(logl((long double)x) / logl((long double)base));
}

static Dec apply_dec(Dec a, int op, Dec b)
{
	switch (op) {
	case OP_ADD: return a + b;
	case OP_SUB: return a - b;
	case OP_MUL: return a * b;
	case OP_DIV:
		if (b == 0)
			return a == 0 ? dec_nan() : dec_inf();
		return a / b;
	case OP_POW: return power(a, b);
	case OP_YPOWX: return power(b, a);
	case OP_ROOT: return root(a, b);
	case OP_LOGY: return logarithm(a, b);
	default: return b;
	}
}

static guint64 apply_int(Calc *c, guint64 a, int op, guint64 b, gboolean *bad)
{
	guint64 m = calc_mask(c);
	a &= m;
	b &= m;
	switch (op) {
	case OP_ADD: return (a + b) & m;
	case OP_SUB: return (a - b) & m;
	case OP_MUL: return (a * b) & m;
	case OP_DIV:
	case OP_MOD:
		if (!b) {
			*bad = TRUE;
			return 0;
		}
		if (c->is_signed) {
			gint64 x = signed_of(c, a), y = signed_of(c, b);
			if (y == -1)                /* (G_MININT64 / -1 overflows) */
				return op == OP_DIV ? (-(guint64)x) & m : 0;
			return (guint64)(op == OP_DIV ? x / y : x % y) & m;
		}
		return op == OP_DIV ? a / b : a % b;
	case OP_AND: return a & b;
	case OP_OR: return a | b;
	case OP_XOR: return a ^ b;
	case OP_NOR: return ~(a | b) & m;
	case OP_SHL: return b >= (guint64)c->bits ? 0 : (a << b) & m;
	case OP_SHR:
		if (c->is_signed) {
			gint64 x = signed_of(c, a);
			return (guint64)(b >= (guint64)c->bits ? (x < 0 ? -1 : 0) : x >> b) & m;
		}
		return b >= (guint64)c->bits ? 0 : a >> b;
	default: return b;
	}
}

static void reduce_top(Calc *c)
{
	Pending *t = &c->stack[--c->depth];
	if (t->op == OP_PAREN)
		return;
	if (prog(c)) {
		gboolean bad = FALSE;
		c->ix = apply_int(c, t->iv, t->op, c->ix, &bad);
		if (bad)
			c->error = ERR_ERROR;
	} else {
		c->x = apply_dec(t->v, t->op, c->x);
		check_error(c);
	}
}

static gboolean right_first(int op)
{
	return op == OP_POW || op == OP_YPOWX || op == OP_ROOT;
}

void calc_binary(Calc *c, int op)
{
	if (c->error || op <= OP_NONE || op >= OP_PAREN)
		return;
	if (!c->entering && c->pending_op != OP_NONE && c->depth > 0 && c->stack[c->depth - 1].op == c->pending_op) {
		/* A change of mind: the last operation chosen instead of the one before. */
		Pending *p = &c->stack[--c->depth];
		c->x = p->v;
		c->ix = p->iv;
		g_string_truncate(c->expr, p->expr_len);
		set_cur(c, NULL);
	}
	commit(c);
	if (c->error)
		return;
	c->fresh = FALSE;
	while (c->depth > 0) {
		Pending *t = &c->stack[c->depth - 1];
		if (t->op == OP_PAREN || RANK[t->op] < RANK[op] || (RANK[t->op] == RANK[op] && right_first(op)))
			break;
		reduce_top(c);
		if (c->error)
			return;
	}
	if (c->depth >= CALC_DEPTH)
		return;
	g_string_append(c->expr, c->cur);
	Pending *p = &c->stack[c->depth++];
	p->v = c->x;
	p->iv = c->ix;
	p->op = op;
	p->expr_len = c->expr->len;
	g_string_append_printf(c->expr, " %s ", calc_op_sign(op));
	set_cur(c, NULL);
	c->pending_op = op;
}

static void tape_line(Calc *c, const char *line)
{
	if (c->tape && line && *line)
		c->tape(line, c->tape_data);
}

/* The sum is done: it goes on the tape, and the next digit starts another. */
static void finish(Calc *c)
{
	g_autofree char *result = c->error ? calc_display(c) : value_text(c);
	g_autofree char *eq = g_strdup_printf("= %s", result);
	tape_line(c, c->expr->str);
	tape_line(c, eq);
	g_string_truncate(c->expr, 0);
	set_cur(c, c->error ? NULL : g_strdup(result));
	c->fresh = TRUE;
	c->pending_op = OP_NONE;
}

void calc_equals(Calc *c)
{
	if (c->error)
		return;
	if (!c->entering && c->pending_op != OP_NONE && !c->cur[0])
		set_cur(c, value_text(c));     /* 2 + = is 2 + 2 */
	commit(c);
	if (c->error) {
		finish(c);
		return;
	}
	if (c->depth == 0) {
		if (c->last_op == OP_NONE) {
			c->fresh = TRUE;
			return;
		}
		g_autofree char *y = prog(c) ? int_text(c, c->last_iy) : show(c, c->last_y, c->seps);
		g_string_truncate(c->expr, 0);
		g_string_append_printf(c->expr, "%s %s %s", c->cur[0] ? c->cur : "", calc_op_sign(c->last_op), y);
		if (!c->cur[0]) {
			g_autofree char *v = value_text(c);
			g_string_prepend(c->expr, v);
		}
		if (prog(c)) {
			gboolean bad = FALSE;
			c->ix = apply_int(c, c->ix, c->last_op, c->last_iy, &bad);
			if (bad)
				c->error = ERR_ERROR;
		} else {
			c->x = apply_dec(c->x, c->last_op, c->last_y);
			check_error(c);
		}
		finish(c);
		return;
	}
	Pending *t = &c->stack[c->depth - 1];
	if (t->op != OP_PAREN) {
		c->last_op = t->op;
		c->last_y = c->x;
		c->last_iy = c->ix;
	}
	g_string_append(c->expr, c->cur);
	for (int i = 0; i < c->depth; i++)
		if (c->stack[i].op == OP_PAREN)
			g_string_append_c(c->expr, ')');
	while (c->depth > 0 && !c->error)
		reduce_top(c);
	c->depth = 0;
	finish(c);
}

/* The tape's text for function FN of the number TEXT. */
static char *fn_text(Calc *c, int fn, const char *text)
{
	static const char *const form[F_COUNT] = {
		[F_SQUARE] = "%s²", [F_CUBE] = "%s³", [F_EXP] = "e^%s", [F_TENX] = "10^%s", [F_TWOX] = "2^%s",
		[F_RECIP] = "1/%s", [F_SQRT] = "√%s", [F_CBRT] = "∛%s", [F_LN] = "ln(%s)", [F_LOG10] = "log₁₀(%s)",
		[F_LOG2] = "log₂(%s)", [F_FACT] = "%s!", [F_SIN] = "sin(%s)", [F_COS] = "cos(%s)", [F_TAN] = "tan(%s)",
		[F_ASIN] = "sin⁻¹(%s)", [F_ACOS] = "cos⁻¹(%s)", [F_ATAN] = "tan⁻¹(%s)", [F_SINH] = "sinh(%s)",
		[F_COSH] = "cosh(%s)", [F_TANH] = "tanh(%s)", [F_ASINH] = "sinh⁻¹(%s)", [F_ACOSH] = "cosh⁻¹(%s)",
		[F_ATANH] = "tanh⁻¹(%s)", [F_NOT] = "NOT(%s)", [F_TWOS] = "2's(%s)", [F_SHL1] = "%s << 1",
		[F_SHR1] = "%s >> 1", [F_ROL] = "RoL(%s)", [F_ROR] = "RoR(%s)", [F_BYTEFLIP] = "byte flip(%s)",
		[F_WORDFLIP] = "word flip(%s)",
	};
	const char *f = form[fn] ? form[fn] : "%s";
	gboolean called = strstr(f, "(%s)") != NULL;
	gboolean angle = c->degrees && fn >= F_SIN && fn <= F_TAN;
	g_autofree char *t = g_strdup_printf("%s%s", text, angle ? "°" : "");
	if (!called && (strchr(text, ' ') || text[0] == '-' || strchr(text, '^')) && text[0] != '(') {
		g_autofree char *w = g_strdup_printf("(%s)", t);
		return g_strdup_printf(f, w);
	}
	return g_strdup_printf(f, t);
}

static Dec trig(Calc *c, int fn, Dec x)
{
	long double r;
	if (c->degrees) {
		/* Whole turns away first, in decimal, and the right angles exactly. */
		Dec t = x - 360 * dec_trunc(x / 360);
		if (t < 0)
			t += 360;
		if (dec_is_integer(t / 90)) {
			int q = (int)(t / 90) % 4;
			static const int s[4] = {0, 1, 0, -1}, k[4] = {1, 0, -1, 0};
			if (fn == F_SIN)
				return s[q];
			if (fn == F_COS)
				return k[q];
			return q % 2 ? dec_nan() : 0;
		}
		r = (long double)t * (3.14159265358979323846264338327950288L / 180);
	} else {
		r = (long double)x;
	}
	long double v = fn == F_SIN ? sinl(r) : fn == F_COS ? cosl(r) : tanl(r);
	/* sin π is 0, not a speck the size of long double's last digit. */
	if (!c->degrees && fabsl(v) < 1e-17L * fmaxl(1, fabsl(r)))
		v = 0;
	return dec_from_ld(v);
}

static Dec arc(Calc *c, int fn, Dec x)
{
	long double v = (long double)x;
	long double r = fn == F_ASIN ? asinl(v) : fn == F_ACOS ? acosl(v) : atanl(v);
	if (c->degrees)
		r *= 180 / 3.14159265358979323846264338327950288L;
	return dec_from_ld(r);
}

static Dec factorial(Dec x)
{
	if (dec_is_integer(x)) {
		if (x < 0)
			return dec_nan();
		if (x >= 4000)
			return dec_inf();
		Dec r = 1;
		for (int i = 2, n = (int)x; i <= n && !dec_is_inf(r); i++)
			r *= i;
		return r;
	}
	return dec_from_ld(tgammal((long double)x + 1));
}

static Dec apply_fn(Calc *c, int fn, Dec x)
{
	long double v = (long double)x;
	switch (fn) {
	case F_SQUARE: return x * x;
	case F_CUBE: return x * x * x;
	case F_EXP: return dec_from_ld(expl(v));
	case F_TENX:
		if (dec_is_integer(x) && x > -6000 && x < 6000)
			return dec_pow10((int)x);
		return dec_from_ld(powl(10, v));
	case F_TWOX:
		if (dec_is_integer(x) && x > -20000 && x < 20000)
			return dec_powi(2, (long)x);
		return dec_from_ld(exp2l(v));
	case F_RECIP: return x == 0 ? dec_inf() : 1 / x;
	case F_SQRT: return root(x, 2);
	case F_CBRT: return root(x, 3);
	case F_LN: return x <= 0 ? (x == 0 ? -dec_inf() : dec_nan()) : dec_from_ld(logl(v));
	case F_LOG10: return x <= 0 ? (x == 0 ? -dec_inf() : dec_nan()) : dec_from_ld(log10l(v));
	case F_LOG2: return x <= 0 ? (x == 0 ? -dec_inf() : dec_nan()) : dec_from_ld(log2l(v));
	case F_FACT: return factorial(x);
	case F_SIN: case F_COS: case F_TAN: return trig(c, fn, x);
	case F_ASIN: case F_ACOS: case F_ATAN: return arc(c, fn, x);
	case F_SINH: return dec_from_ld(sinhl(v));
	case F_COSH: return dec_from_ld(coshl(v));
	case F_TANH: return dec_from_ld(tanhl(v));
	case F_ASINH: return dec_from_ld(asinhl(v));
	case F_ACOSH: return dec_from_ld(acoshl(v));
	case F_ATANH: return dec_from_ld(atanhl(v));
	default: return x;
	}
}

static guint64 swap_units(guint64 v, int bits, int unit)
{
	guint64 r = 0, m = ((guint64)1 << unit) - 1;
	for (int i = 0; i < bits / unit; i++)
		r |= ((v >> (i * unit)) & m) << (bits - unit - i * unit);
	return r;
}

static guint64 apply_int_fn(Calc *c, int fn, guint64 v)
{
	guint64 m = calc_mask(c);
	int b = c->bits;
	v &= m;
	switch (fn) {
	case F_NOT: return ~v & m;
	case F_TWOS: return -v & m;
	case F_SHL1: return (v << 1) & m;
	case F_SHR1: return c->is_signed ? (guint64)(signed_of(c, v) >> 1) & m : v >> 1;
	case F_ROL: return ((v << 1) | (v >> (b - 1))) & m;
	case F_ROR: return ((v >> 1) | (v << (b - 1))) & m;
	case F_BYTEFLIP: return b > 8 ? swap_units(v, b, 8) : v;
	case F_WORDFLIP: return b > 16 ? swap_units(v, b, 16) : v;
	default: return v;
	}
}

void calc_unary(Calc *c, int fn)
{
	if (c->error || fn < 0 || fn >= F_COUNT || (fn >= F_NOT) != prog(c))
		return;
	commit(c);
	if (c->error)
		return;
	/* The tape's text for the number: what was typed, a result, or a bracket's sum. */
	g_autofree char *text = NULL;
	if (c->cur[0]) {
		text = g_strdup(c->cur);
	} else if (c->group >= 0 && (gsize)c->group <= c->expr->len) {
		text = g_strdup(c->expr->str + c->group);
		g_string_truncate(c->expr, c->group);
	} else {
		text = value_text(c);
	}
	if (prog(c))
		c->ix = apply_int_fn(c, fn, c->ix);
	else
		c->x = apply_fn(c, fn, c->x);
	check_error(c);
	set_cur(c, fn_text(c, fn, text));
	c->pending_op = OP_NONE;
	if (c->depth == 0 && !c->entering) {
		/* On its own (not inside a sum): on the tape at once. */
		g_string_truncate(c->expr, 0);
		g_string_append(c->expr, c->cur);
		finish(c);
	}
}

void calc_percent(Calc *c)
{
	if (prog(c)) {
		calc_binary(c, OP_MOD);
		return;
	}
	if (c->error)
		return;
	commit(c);
	g_autofree char *text = c->cur[0] ? g_strdup(c->cur) : value_text(c);
	Pending *t = c->depth ? &c->stack[c->depth - 1] : NULL;
	if (t && (t->op == OP_ADD || t->op == OP_SUB))
		c->x = t->v * c->x / 100;     /* 50 + 10% is 50 + 5 */
	else
		c->x = c->x / 100;
	set_cur(c, g_strdup_printf("%s%%", text));
	c->pending_op = OP_NONE;
}

void calc_negate(Calc *c)
{
	if (c->error)
		return;
	if (prog(c)) {
		if (c->entering)
			commit(c);
		c->ix = -c->ix & calc_mask(c);
		g_autofree char *t = c->cur[0] ? g_strdup(c->cur) : value_text(c);
		set_cur(c, g_strdup_printf("-(%s)", t));
		return;
	}
	if (c->entering) {
		char *e = strchr(c->entry, 'e');
		char *at = e ? e + 1 : c->entry;
		if (*at == '-')
			memmove(at, at + 1, strlen(at));
		else if (strlen(c->entry) + 2 < sizeof c->entry) {
			memmove(at + 1, at, strlen(at) + 1);
			*at = '-';
		}
		return;
	}
	if (c->fresh || c->pending_op != OP_NONE) {
		/* After = or an operation, ± starts a new number: -0, to type into. */
		start_entry(c);
		strcpy(c->entry, "-0");
		return;
	}
	c->x = -c->x;
	g_autofree char *t = c->cur[0] ? g_strdup(c->cur) : value_text(c);
	set_cur(c, t[0] == '-' ? g_strdup(t + 1) : g_strdup_printf("-%s", t));
}

int calc_open_brackets(Calc *c)
{
	int n = 0;
	for (int i = 0; i < c->depth; i++)
		n += c->stack[i].op == OP_PAREN;
	return n;
}

void calc_open(Calc *c)
{
	if (c->error || c->depth >= CALC_DEPTH)
		return;
	if (c->entering && strcmp(c->entry, "0"))
		calc_binary(c, OP_MUL);         /* 2( is 2 × ( */
	new_sum_if_done(c);
	Pending *p = &c->stack[c->depth++];
	p->v = 0;
	p->iv = 0;
	p->op = OP_PAREN;
	p->expr_len = c->expr->len;
	g_string_append_c(c->expr, '(');
	set_cur(c, NULL);
	c->pending_op = OP_NONE;
}

void calc_close(Calc *c)
{
	if (c->error || !calc_open_brackets(c))
		return;
	if (!c->entering && c->pending_op != OP_NONE && !c->cur[0])
		set_cur(c, value_text(c));
	commit(c);
	g_string_append(c->expr, c->cur);
	while (c->depth > 0 && c->stack[c->depth - 1].op != OP_PAREN && !c->error)
		reduce_top(c);
	if (c->error)
		return;
	gssize start = c->stack[c->depth - 1].expr_len;
	c->depth--;
	g_string_append_c(c->expr, ')');
	set_cur(c, NULL);
	c->group = start;
	c->pending_op = OP_NONE;
}

gboolean calc_shows_c(Calc *c)
{
	return c->error || (c->entering && strcmp(c->entry, "0"));
}

void calc_clear_all(Calc *c)
{
	c->depth = 0;
	c->x = 0;
	c->ix = 0;
	strcpy(c->entry, "0");
	c->entering = FALSE;
	c->error = ERR_NONE;
	c->pending_op = OP_NONE;
	c->last_op = OP_NONE;
	g_string_truncate(c->expr, 0);
	set_cur(c, NULL);
	c->fresh = FALSE;
}

/* The Programmer calculator's C: only the number being typed. */
void calc_clear_entry(Calc *c)
{
	if (c->error) {
		calc_clear_all(c);
		return;
	}
	if (!c->entering) {
		new_sum_if_done(c);
		c->entering = TRUE;
	}
	strcpy(c->entry, "0");
}

void calc_clear(Calc *c)
{
	if (calc_shows_c(c) && !c->error) {
		strcpy(c->entry, "0");      /* C: the number being typed; AC next */
		return;
	}
	calc_clear_all(c);
}

void calc_memory(Calc *c, int what)
{
	if (prog(c))
		return;
	if (what == MEM_CLEAR) {
		c->memory = 0;
		c->have_memory = FALSE;
		return;
	}
	if (what == MEM_RECALL) {
		if (c->error)
			calc_clear_all(c);
		new_sum_if_done(c);
		c->entering = FALSE;
		c->x = c->memory;
		set_cur(c, show(c, c->memory, c->seps));
		c->pending_op = OP_NONE;
		return;
	}
	if (c->error)
		return;
	commit(c);
	c->memory = what == MEM_ADD ? c->memory + c->x : c->memory - c->x;
	c->have_memory = TRUE;
}

void calc_constant(Calc *c, int which)
{
	if (prog(c))
		return;
	if (c->error)
		calc_clear_all(c);
	new_sum_if_done(c);
	c->entering = FALSE;
	c->pending_op = OP_NONE;
	if (which == CONST_PI) {
		c->x = DEC_PI;
		set_cur(c, g_strdup("π"));
	} else if (which == CONST_E) {
		c->x = DEC_E;
		set_cur(c, g_strdup("e"));
	} else {
		c->x = dec_round_sig(dec_from_ld((long double)g_random_double()), 16);
		set_cur(c, show(c, c->x, c->seps));
	}
}

/* ---- Kinds of calculator ---- */

void calc_set_mode(Calc *c, int mode)
{
	if (mode < 0 || mode >= MODE_COUNT || mode == c->mode)
		return;
	commit(c);
	if (prog(c)) {
		c->x = c->is_signed ? (Dec)signed_of(c, c->ix) : (Dec)(c->ix & calc_mask(c));
	} else if (mode == MODE_PROGRAMMER) {
		Dec t = c->error ? 0 : dec_trunc(c->x);
		guint64 v;
		if (t >= 0)
			v = t < 18446744073709551615.DL ? (guint64)t : ~(guint64)0;
		else
			v = -t < 9223372036854775808.DL ? -(guint64)(-t) : (guint64)1 << 63;
		c->ix = v & calc_mask(c);
	}
	gboolean was_error = c->error;
	Dec x = c->x;
	guint64 ix = c->ix;
	c->mode = mode;
	calc_clear_all(c);
	if (!was_error) {
		c->x = x;
		c->ix = ix;
	}
	c->second = FALSE;
}

void calc_set_base(Calc *c, int base)
{
	if (base != 16 && base != 10 && base != 8)
		return;
	commit(c);
	c->base = base;
}

void calc_set_bits(Calc *c, int bits)
{
	if (bits != 8 && bits != 16 && bits != 32 && bits != 64)
		return;
	commit(c);
	c->bits = bits;
	c->ix &= calc_mask(c);
	for (int i = 0; i < c->depth; i++)
		c->stack[i].iv &= calc_mask(c);
}

void calc_set_signed(Calc *c, gboolean on)
{
	commit(c);
	c->is_signed = on;
}

void calc_flip_bit(Calc *c, int bit)
{
	if (!prog(c) || bit < 0 || bit >= c->bits)
		return;
	if (c->error)
		calc_clear_all(c);
	commit(c);
	new_sum_if_done(c);
	c->ix ^= (guint64)1 << bit;
	set_cur(c, int_text(c, c->ix));
	c->pending_op = OP_NONE;
}

/* A number copied from elsewhere: "1,234.5", " -3e2 ", "0x1F", "−7". */
gboolean calc_paste(Calc *c, const char *text)
{
	if (!text)
		return FALSE;
	GString *s = g_string_new("");
	for (const char *p = text; *p; p = g_utf8_next_char(p)) {
		gunichar u = g_utf8_get_char(p);
		if (u == 0x2212 || u == 0x2013)
			g_string_append_c(s, '-');
		else if (u == ',' || u == '_' || u == '\'' || g_unichar_isspace(u) || u == 0xa0 || u == 0x2009 || u == 0x202f)
			continue;
		else if (u < 128)
			g_string_append_c(s, (char)u);
		else {
			g_string_free(s, TRUE);
			return FALSE;
		}
	}
	gboolean ok = FALSE;
	if (prog(c)) {
		const char *p = s->str;
		gboolean neg = *p == '-';
		if (neg || *p == '+')
			p++;
		int base = c->base;
		if (!g_ascii_strncasecmp(p, "0x", 2))
			base = 16, p += 2;
		else if (!g_ascii_strncasecmp(p, "0o", 2))
			base = 8, p += 2;
		else if (!g_ascii_strncasecmp(p, "0b", 2))
			base = 2, p += 2;
		char *end = NULL;
		guint64 v = *p ? g_ascii_strtoull(p, &end, base) : 0;
		if (*p && end && !*end) {
			if (c->error)
				calc_clear_all(c);
			new_sum_if_done(c);
			c->entering = FALSE;
			c->ix = (neg ? -v : v) & calc_mask(c);
			set_cur(c, int_text(c, c->ix));
			ok = TRUE;
		}
	} else {
		Dec v;
		if (s->len && dec_parse(s->str, &v) && !dec_is_nan(v)) {
			if (c->error)
				calc_clear_all(c);
			new_sum_if_done(c);
			c->entering = FALSE;
			c->x = v;
			set_cur(c, show(c, v, c->seps));
			check_error(c);
			ok = TRUE;
		}
	}
	if (ok)
		c->pending_op = OP_NONE;
	g_string_free(s, TRUE);
	return ok;
}

void calc_init(Calc *c)
{
	memset(c, 0, sizeof *c);
	c->mode = MODE_BASIC;
	c->base = 10;
	c->bits = 64;
	c->seps = TRUE;
	c->degrees = TRUE;
	c->places = -1;
	c->expr = g_string_new("");
	c->cur = g_strdup("");
	c->group = -1;
	strcpy(c->entry, "0");
}

/* ---- The self-test: g4-calculator --self-test ---- */

/* Keys as letters: digits, + - * / = . ( ) % n (±), c (clear), and {words}. */
void calc_feed(Calc *c, const char *keys)
{
	static const struct { const char *w; int kind, arg; } words[] = {
		{"sin", 1, F_SIN}, {"cos", 1, F_COS}, {"tan", 1, F_TAN}, {"asin", 1, F_ASIN}, {"sqrt", 1, F_SQRT},
		{"cbrt", 1, F_CBRT}, {"sq", 1, F_SQUARE}, {"fact", 1, F_FACT}, {"log10", 1, F_LOG10}, {"ln", 1, F_LN},
		{"exp", 1, F_EXP}, {"tenx", 1, F_TENX}, {"recip", 1, F_RECIP}, {"not", 1, F_NOT}, {"twos", 1, F_TWOS},
		{"rol", 1, F_ROL}, {"ror", 1, F_ROR}, {"bflip", 1, F_BYTEFLIP}, {"wflip", 1, F_WORDFLIP},
		{"shl", 1, F_SHL1}, {"shr", 1, F_SHR1},
		{"pow", 2, OP_POW}, {"root", 2, OP_ROOT}, {"and", 2, OP_AND}, {"or", 2, OP_OR}, {"xor", 2, OP_XOR},
		{"nor", 2, OP_NOR}, {"xshl", 2, OP_SHL}, {"xshr", 2, OP_SHR}, {"logy", 2, OP_LOGY},
		{"pi", 3, CONST_PI}, {"e", 3, CONST_E}, {"m+", 4, MEM_ADD}, {"m-", 4, MEM_SUB}, {"mr", 4, MEM_RECALL},
		{"mc", 4, MEM_CLEAR}, {"deg", 5, 1}, {"rad", 5, 0}, {"ee", 6, 0}, {"back", 7, 0}, {"signed", 8, 1},
	};
	for (const char *k = keys; *k; k++) {
		if (*k == '{') {
			const char *end = strchr(k, '}');
			if (!end)
				return;
			g_autofree char *w = g_strndup(k + 1, end - k - 1);
			k = end;
			if (g_str_has_prefix(w, "mode:")) { calc_set_mode(c, atoi(w + 5)); continue; }
			if (g_str_has_prefix(w, "base:")) { calc_set_base(c, atoi(w + 5)); continue; }
			if (g_str_has_prefix(w, "bits:")) { calc_set_bits(c, atoi(w + 5)); continue; }
			if (g_str_has_prefix(w, "bit:")) { calc_flip_bit(c, atoi(w + 4)); continue; }
			if (g_str_has_prefix(w, "places:")) { c->places = atoi(w + 7); continue; }
			if (g_str_has_prefix(w, "paste:")) { calc_paste(c, w + 6); continue; }
			if (g_str_has_prefix(w, "hex:")) { calc_digits(c, w + 4); continue; }
			for (guint i = 0; i < G_N_ELEMENTS(words); i++) {
				if (strcmp(w, words[i].w))
					continue;
				switch (words[i].kind) {
				case 1: calc_unary(c, words[i].arg); break;
				case 2: calc_binary(c, words[i].arg); break;
				case 3: calc_constant(c, words[i].arg); break;
				case 4: calc_memory(c, words[i].arg); break;
				case 5: c->degrees = words[i].arg; break;
				case 6: calc_ee(c); break;
				case 7: calc_backspace(c); break;
				case 8: calc_set_signed(c, TRUE); break;
				}
			}
			continue;
		}
		switch (*k) {
		case '+': calc_binary(c, OP_ADD); break;
		case '-': calc_binary(c, OP_SUB); break;
		case '*': calc_binary(c, OP_MUL); break;
		case '/': calc_binary(c, OP_DIV); break;
		case '=': calc_equals(c); break;
		case '.': calc_point(c); break;
		case '(': calc_open(c); break;
		case ')': calc_close(c); break;
		case '%': calc_percent(c); break;
		case 'n': calc_negate(c); break;
		case 'c': calc_clear(c); break;
		default:
			if (g_ascii_isdigit(*k))
				calc_digit(c, *k - '0');
		}
	}
}

static GString *self_tape;

static void self_tape_add(const char *line, gpointer data)
{
	(void)data;
	g_string_append_printf(self_tape, "%s\n", line);
}

int calc_self_test(void)
{
	static const struct { const char *keys, *want; } cases[] = {
		{"0.1+0.2=", "0.3"},
		{"0.1+0.2-0.3=", "0"},
		{"1/3*3=", "1"},
		{"0.1*3=", "0.3"},
		{"2{pow}64=", "18,446,744,073,709,551,616"},
		{"2{pow}70=", "1.180591620717411e21"},
		{"{deg}30{sin}", "0.5"},
		{"{deg}180{sin}", "0"},
		{"{deg}90{cos}", "0"},
		{"{deg}45{tan}", "1"},
		{"{deg}0.5{asin}", "30"},
		{"{rad}{pi}{sin}", "0"},
		{"{rad}{pi}{cos}", "-1"},
		{"1/0=", "Error"},
		{"0/0=", "Not a number"},
		{"1n{sqrt}", "Not a number"},
		{"2+3*4=", "14"},
		{"(2+3)*4=", "20"},
		{"2+3==", "8"},
		{"50+10%=", "55"},
		{"2{sqrt}", "1.414213562373095"},
		{"27{cbrt}", "3"},
		{"8{root}3=", "2"},
		{"10{fact}", "3,628,800"},
		{"100{log10}", "2"},
		{"{e}{ln}", "1"},
		{"1{exp}", "2.718281828459045"},
		{"2{tenx}", "100"},
		{"5{m+}2{m+}c{mr}", "7"},
		{"1.5{ee}3=", "1,500"},
		{"1{ee}5n=", "0.00001"},
		{"1/7=", "0.1428571428571429"},
		{"123456789*987654321=", "121,932,631,112,635,269"},
		{"5n*3=", "-15"},
		{"123{back}", "12"},
		{"1/1000000000=", "1e-9"},
		{"0.000123", "0.000123"},
		{"12345678901234567", "1,234,567,890,123,456"},
		{"9{recip}", "0.1111111111111111"},
		{"2+*3=", "6"},
		{"{paste:1,234.5}", "1,234.5"},
		{"{paste: −3e2 }", "-300"},
		{"{mode:2}{base:16}{hex:FF}{base:10}", "255"},
		{"{mode:2}{bits:8}300", "30"},
		{"{mode:2}{bits:16}{base:16}{hex:FFFF}+1=", "0"},
		{"{mode:2}{bits:8}{base:16}0{not}", "FF"},
		{"{mode:2}{bits:8}{signed}0{not}", "-1"},
		{"{mode:2}{bits:8}{base:16}{hex:F}{bit:7}", "8F"},
		{"{mode:2}{bits:32}{base:16}{hex:12345678}{bflip}", "7856 3412"},
		{"{mode:2}{bits:16}{base:16}{hex:8000}{rol}", "1"},
		{"{mode:2}7{and}3=", "3"},
		{"{mode:2}6{xor}3=", "5"},
		{"{mode:2}1{xshl}4=", "16"},
		{"{mode:2}7/2=", "3"},
		{"{mode:2}7%3=", "1"},
		{"{mode:2}5/0=", "Error"},
		{"{mode:2}{base:16}{paste:0x1F}", "1F"},
		{"{mode:2}{bits:64}{base:16}{hex:FFFFFFFFFFFFFFFF}{base:10}", "18,446,744,073,709,551,615"},
		{"2.5{mode:2}", "2"},
		{"{places:2}1/3=", "0.33"},
		{"{places:2}2", "2"},
		{"{places:2}2+0=", "2.00"},
		{"{places:0}2.5+0=", "3"},
		{"{places:3}1/1000000000=", "0.000"},
		{"{places:2}0.001n+0=", "0.00"},
		{"{places:2}0.006+0=", "0.01"},
		{"{places:1}0.05+0=", "0.1"},
		{"{places:2}0.995+0=", "1.00"},
		{"{places:2}1234.5+0=", "1,234.50"},
		{"{places:4}2{pow}70=", "1.180591620717411e21"},
		{"{places:2}2{pow}64=", "18,446,744,073,709,551,616.00"},
		{"{places:15}1/3=", "0.333333333333333"},
	};
	int bad = 0;
	self_tape = g_string_new("");
	for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
		Calc c;
		calc_init(&c);
		c.tape = self_tape_add;
		calc_feed(&c, cases[i].keys);
		g_autofree char *got = calc_display(&c);
		gboolean ok = !strcmp(got, cases[i].want);
		printf("%s  %-44s %s%s%s\n", ok ? "ok  " : "FAIL", cases[i].keys, got, ok ? "" : "   wanted ", ok ? "" : cases[i].want);
		bad += !ok;
		g_string_free(c.expr, TRUE);
		g_free(c.cur);
	}
	/* The tape of one sum. */
	Calc c;
	calc_init(&c);
	c.tape = self_tape_add;
	g_string_truncate(self_tape, 0);
	calc_feed(&c, "2+3*4={deg}30{sin}");
	const char *want = "2 + 3 × 4\n= 14\nsin(30°)\n= 0.5\n";
	gboolean ok = !strcmp(self_tape->str, want);
	printf("%s  tape: %s", ok ? "ok  " : "FAIL", self_tape->str);
	bad += !ok;
	printf("%d of %u failed\n", bad, (unsigned)G_N_ELEMENTS(cases) + 1);
	return bad ? 1 : 0;
}
