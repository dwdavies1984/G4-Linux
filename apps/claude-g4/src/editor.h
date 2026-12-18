/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The text editor tool (text_editor_20250728, str_replace_based_edit_tool):
 * view, create, str_replace and insert. */
#ifndef EDITOR_H
#define EDITOR_H

#include <cjson/cJSON.h>

/* Runs one command; returns the text to send back to Claude (caller frees). */
char *editor_run(const cJSON *input, int max_chars, int *is_error);
int editor_is_write(const cJSON *input);

#endif
