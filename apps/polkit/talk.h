/* SPDX-License-Identifier: GPL-2.0-or-later */
/* talk.h: how g4-polkit-agent and its window, g4-polkit-dialog, talk. In lines, over the
 * dialog's standard input and output (pipes only the two hold): a word, and for some
 * words a value in base64, so that nothing in a value can break a line.
 *
 * The agent says (to the dialog):
 *   program V   who asks ("Software Update"), for the heading
 *   message V   polkit's own words, under it
 *   icon V      the action's icon
 *   person V    one who may answer, as shown ("Dylan Davies (dylan)"), in order
 *   show        build the window and show it
 *   prompt V / prompt-shown V   a further question from PAM, typed hidden or shown
 *   note V / error V            something PAM says
 *   wrong       the password didn't work: ask again
 * and closes the pipe when it's done (the dialog then goes).
 *
 * The dialog says (to the agent):
 *   answer N V  OK: the Nth person, and what was typed (V)
 *   cancel      Cancel, Escape or the close button */
#pragma once

#include <glib.h>
#include <string.h>
#include <unistd.h>

/* One line: WORD, and VALUE if given. Written whole, or not at all (a pipe gone). */
static inline void talk_send(int fd, const char *word, const char *value)
{
	if (fd < 0)
		return;
	gchar *v = value ? g_base64_encode((const guchar *)value, strlen(value)) : NULL;
	gchar *line = g_strdup_printf("%s%s%s\n", word, v ? " " : "", v ? v : "");
	size_t len = strlen(line), done = 0;
	while (done < len) {
		ssize_t n = write(fd, line + done, len - done);
		if (n <= 0)
			break;
		done += n;
	}
	g_free(line);
	g_free(v);
}
