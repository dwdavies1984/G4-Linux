/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-define: a word's meaning on the command line, for Search (Command-Space) and
 * scripts. Needs only GLib, so it starts in a moment.
 *
 *   g4-define [--max N] WORD...     the entry: first line "HEADWORD<tab>PRONUNCIATION"
 *                                   (IPA; empty if none), then up to N (3) lines
 *                                   "PART OF SPEECH<tab>DEFINITION", the commonest
 *                                   meaning of each part of speech first
 *   g4-define --complete [--max N] PREFIX    the words beginning with it, one a line
 *
 * Exit status: 0 found, 1 not in the dictionary, 2 wrong use, 3 no dictionary installed.
 * "ran" gives run's entry (HEADWORD says which word it is). */
#include "wn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
	int max = 3;
	gboolean complete = FALSE;
	GString *word = g_string_new(NULL);
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--max") && i + 1 < argc) {
			max = atoi(argv[++i]);
			max = MAX(max, 1);
		}
		else if (!strcmp(argv[i], "--complete"))
			complete = TRUE;
		else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			printf("usage: g4-define [--max N] WORD...\n       g4-define --complete [--max N] PREFIX\n");
			return 0;
		} else
			g_string_append_printf(word, word->len ? " %s" : "%s", argv[i]);
	}
	if (!word->len) {
		fprintf(stderr, "usage: g4-define [--max N] WORD...\n");
		return 2;
	}
	if (!wn_open()) {
		fprintf(stderr, "g4-define: no dictionary installed\n");
		return 3;
	}
	if (complete) {
		int found = 0;
		GPtrArray *w = wn_prefix(word->str, max, &found);
		for (guint i = 0; i < w->len; i++)
			printf("%s\n", (char *)w->pdata[i]);
		return w->len ? 0 : 1;
	}
	WnEntry *e = wn_lookup(word->str);
	if (!e)
		return 1;
	printf("%s\t%s\n", e->word, e->pron ? e->pron : "");
	/* Round the parts of speech: each one's commonest meaning, then each one's next. */
	int shown = 0;
	for (guint k = 0; shown < max; k++) {
		gboolean more = FALSE;
		for (guint p = 0; p < e->parts->len && shown < max; p++) {
			WnPart *part = e->parts->pdata[p];
			if (k >= part->senses->len)
				continue;
			WnSense *s = part->senses->pdata[k];
			printf("%s\t%s\n", wn_pos_name(s->pos), s->def);
			shown++;
			more = TRUE;
		}
		if (!more)
			break;
	}
	wn_entry_free(e);
	return 0;
}
