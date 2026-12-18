/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A log line's parts: its time, the program that said it, and what it said, from the
 * formats G4 Linux's logs are in:
 *
 *   Dec 17 16:00:01 powerbook dhcpcd[812]: wlan0: leased 192.168.1.20      syslog
 *   2026-12-17T16:00:01.123+13:00 powerbook dhcpcd 812 - - wlan0: ...      syslog, RFC 5424
 *   2026-12-17 16:00:01 g4-dm[402]: the session started                    the login window
 *   (g4-shell:1234): Gtk-WARNING **: 16:30:44.896: the message             GLib, in the session's log
 *   g4-shell-Message: 16:30:44.896: the message
 *   [    12.345] (EE) the message                                          the X server
 *   16:00:01.123456 kernel: the message                                    the kernel (made here)
 *   g4-wm: the message                                                     anything else that names itself
 *
 * and whether it's an error or a warning (the X server's (EE) and (WW), GLib's levels,
 * the kernel's priority, or the words). */
#include "console.h"
#include <string.h>

static gboolean digits(const char *s, int n)
{
	for (int i = 0; i < n; i++)
		if (!g_ascii_isdigit(s[i]))
			return FALSE;
	return TRUE;
}

static gboolean has_word(const char *s, guint len, const char *w)
{
	gsize wl = strlen(w);
	for (guint i = 0; i + wl <= len; i++)
		if (!g_ascii_strncasecmp(s + i, w, wl))
			return TRUE;
	return FALSE;
}

/* The program's name: up to "[" or ":" (no spaces). */
static guint name_len(const char *s, guint len)
{
	guint i = 0;
	while (i < len && i < 40 && s[i] != ':' && s[i] != '[' && s[i] != ' ')
		i++;
	return i < len && (s[i] == ':' || s[i] == '[') ? i : 0;
}

static guint skip_to_message(const char *s, guint at, guint len)
{
	while (at < len && s[at] != ':')
		at++;
	if (at < len)
		at++;
	while (at < len && s[at] == ' ')
		at++;
	return at;
}

void parse_line(const char *s, guint len, Entry *e)
{
	e->time_at = e->time_len = e->proc_at = e->proc_len = e->msg_at = 0;
	e->level = 0;
	guint at = 0;
	if (len >= 16 && g_ascii_isalpha(s[0]) && s[3] == ' ' && s[6] == ' ' && s[9] == ':' && s[12] == ':') {
		/* "Dec 17 16:00:01 host prog[pid]: msg" */
		e->time_len = 15;
		at = 16;
		while (at < len && s[at] != ' ')       /* (the host) */
			at++;
		at++;
		e->proc_at = (guint16)MIN(at, len);
		e->proc_len = (guint16)name_len(s + e->proc_at, len - e->proc_at);
		e->msg_at = (guint16)skip_to_message(s, e->proc_at, len);
	} else if (len >= 20 && digits(s, 4) && s[4] == '-' && s[7] == '-' && (s[10] == 'T' || s[10] == ' ') && s[13] == ':') {
		guint t = 0;
		while (t < len && s[t] != ' ')
			t++;
		if (s[10] == ' ' && t < len) {         /* "2026-12-17 16:00:01 g4-dm[402]: msg" */
			t++;
			while (t < len && s[t] != ' ')
				t++;
			e->time_len = (guint16)t;
			e->proc_at = (guint16)MIN(t + 1, len);
			e->proc_len = (guint16)name_len(s + e->proc_at, len - e->proc_at);
			e->msg_at = (guint16)skip_to_message(s, e->proc_at, len);
		} else {                                /* RFC 5424: time host app pid msgid sd msg */
			e->time_len = (guint16)t;
			at = t;
			for (int field = 0; field < 5 && at < len; field++) {
				at++;
				guint b = at;
				while (at < len && s[at] != ' ')
					at++;
				if (field == 1) {
					e->proc_at = (guint16)b;
					e->proc_len = (guint16)(at - b);
				}
			}
			e->msg_at = (guint16)MIN(at + 1, len);
		}
	} else if (len >= 4 && s[0] == '(' && memchr(s, ')', MIN(len, 60))) {
		/* "(prog:1234): Domain-LEVEL **: 16:30:44.896: msg" */
		e->proc_at = 1;
		guint i = 1;
		while (i < len && s[i] != ':' && s[i] != ')')
			i++;
		e->proc_len = (guint16)(i - 1);
		const char *lv = s + i;
		guint rest = len - i;
		if (has_word(lv, MIN(rest, 40), "CRITICAL") || has_word(lv, MIN(rest, 40), "ERROR"))
			e->level = 'E';
		else if (has_word(lv, MIN(rest, 40), "WARNING"))
			e->level = 'W';
		const char *stars = g_strstr_len(lv, MIN(rest, 60), "**: ");
		e->msg_at = (guint16)(stars ? (guint)(stars - s) + 4 : skip_to_message(s, i, len));
		/* its time comes after the stars: shown as the time, not in the message */
		if (stars && len >= e->msg_at + 14u && s[e->msg_at + 2] == ':' && s[e->msg_at + 5] == ':' && s[e->msg_at + 12] == ':') {
			e->time_at = e->msg_at;
			e->time_len = 12;
			e->msg_at += 14;
		}
		return;
	} else if (len >= 14 && s[0] == '[' && (s[1] == ' ' || g_ascii_isdigit(s[1])) && memchr(s, ']', MIN(len, 16))) {
		/* the X server: "[    12.345] (EE) msg" */
		const char *close = memchr(s, ']', MIN(len, 16));
		e->time_len = (guint16)(close - s + 1);
		e->proc_at = 0;
		e->proc_len = 0;
		at = e->time_len;
		while (at < len && s[at] == ' ')
			at++;
		if (len >= at + 4 && s[at] == '(' && s[at + 3] == ')') {
			if (!strncmp(s + at, "(EE)", 4))
				e->level = 'E';
			else if (!strncmp(s + at, "(WW)", 4))
				e->level = 'W';
		}
		e->msg_at = (guint16)at;
	} else if (len >= 9 && digits(s, 2) && s[2] == ':' && s[5] == ':') {
		/* "16:00:01.123456 kernel: msg" (the kernel's, as made here; the level after "<") */
		guint t = 0;
		while (t < len && s[t] != ' ')
			t++;
		e->time_len = (guint16)t;
		e->proc_at = (guint16)MIN(t + 1, len);
		e->proc_len = (guint16)name_len(s + e->proc_at, len - e->proc_at);
		e->msg_at = (guint16)skip_to_message(s, e->proc_at, len);
	} else {
		guint n = name_len(s, len);
		if (n) {                               /* "g4-wm: msg", "prog-Message: 16:30:44.896: msg" */
			e->proc_len = (guint16)n;
			static const char *const kinds[] = {"-Message", "-WARNING", "-CRITICAL", "-INFO", "-DEBUG"};
			for (guint k = 0; k < G_N_ELEMENTS(kinds); k++) {
				const char *at = g_strstr_len(s, n, kinds[k]);
				if (at) {
					e->proc_len = (guint16)(at - s);
					e->level = k == 1 ? 'W' : k == 2 ? 'E' : 0;
					break;
				}
			}
			e->msg_at = (guint16)skip_to_message(s, n, len);
			if (len >= e->msg_at + 14u && s[e->msg_at + 2] == ':' && s[e->msg_at + 5] == ':' && s[e->msg_at + 12] == ':') {
				e->time_at = e->msg_at;
				e->time_len = 12;
				e->msg_at += 14;
			}
		}
	}
	if (e->msg_at > len)
		e->msg_at = (guint16)len;
	if (!e->level) {
		const char *m = s + e->msg_at;
		guint ml = len - e->msg_at;
		if (has_word(m, ml, "error") || has_word(m, ml, "failed") || has_word(m, ml, "fault") || has_word(m, ml, "segfault") ||
		    has_word(m, ml, "Oops") || has_word(m, ml, "BUG:") || has_word(m, ml, "CRITICAL") || has_word(m, ml, "panic"))
			e->level = 'E';
		else if (has_word(m, ml, "warning") || has_word(m, ml, "WARN"))
			e->level = 'W';
	}
}
