/* SPDX-License-Identifier: GPL-2.0-or-later */
/* WordNet, read where it lies: the database's own files (index.* sorted, data.* found by
 * their byte offsets), mapped into memory and searched in place, so nothing is loaded or
 * converted, and a word found takes a few page reads. Pronunciations from the CMU
 * Pronouncing Dictionary (a sorted copy, "pronounce"), shown in IPA.
 *
 * Needs only GLib: Dictionary uses it, and so does g4-define (for Search). */
#pragma once
#include <glib.h>

typedef struct {
	char pos;               /* 'n' noun, 'v' verb, 'a' adjective, 'r' adverb */
	char *def;              /* the definition */
	GPtrArray *examples;    /* char*: sentences using it */
	GPtrArray *synonyms;    /* char*: the other words for this sense */
	GPtrArray *similar;     /* char*: adjectives near it in meaning */
	GPtrArray *antonyms;    /* char* */
	GPtrArray *broader;     /* char*: what it is a kind of */
} WnSense;

typedef struct {
	char pos;
	GPtrArray *senses;      /* WnSense*, the commonest first */
} WnPart;

typedef struct {
	char *word;             /* the headword, as written ("Einstein", "computer virus") */
	char *asked;            /* the word asked for, when this is what it's a form of ("ran"), else NULL */
	char *pron;             /* in IPA, or NULL */
	GPtrArray *parts;       /* WnPart*: noun, verb, adjective, adverb */
	GPtrArray *forms;       /* char*: other words it's a form of, as "see (verb)" */
} WnEntry;

gboolean wn_open(void);                 /* finds the database (FALSE: none installed) */
void wn_forget(void);                   /* none found: look again at the next wn_open() */
const char *wn_where(void);             /* its folder */
/* The words that begin with prefix, in dictionary order (as shown: spaces, not "_"),
 * at most max of them; *found: how many there are (to 5000). */
GPtrArray *wn_prefix(const char *prefix, int max, int *found);
WnEntry *wn_lookup(const char *word);   /* NULL: not in it */
void wn_entry_free(WnEntry *e);
char *wn_pronounce(const char *word);   /* IPA, or NULL */
const char *wn_pos_name(char pos);      /* "noun", "verb", "adjective", "adverb" */
char *wn_base(const char *word);        /* the dictionary form it's a form of ("ran": run), or NULL */
