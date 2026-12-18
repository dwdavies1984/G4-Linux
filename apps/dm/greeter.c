/* SPDX-License-Identifier: GPL-2.0-or-later */
/* greeter.c: what the login window (g4-login) sends.
 *
 * WDM's protocol, which g4-login already speaks: on its file descriptor (3 here) the
 * name and the password, each a length byte and that many bytes; then any number of
 * extensions, each a code byte and a string (a length byte and its bytes), ending
 * with a 0 code:
 *
 *   1 STRING   the session: "basic" when Shift was held (g4-login --g4-dm says so
 *              this way; under WDM it always sends "WindowMaker")
 *   2 STRING   Restart (with an empty name and password)
 *   3 STRING   Shut Down (likewise)
 *   5 STRING   Sleep (likewise; the login window stays)
 *
 * Code 4 (WDM's "quit the display manager") and anything else are refused: the login
 * window can't stop g4-dm. g4-dm answers with SIGUSR1 when the name or password is
 * wrong; with a byte on the socket (a WHY_ reason, dm.h) and then SIGUSR2 when the
 * login was refused for another reason; and with SIGTERM when it's time to go. */
#define _GNU_SOURCE
#include "dm.h"

#include <string.h>

/* Read a length byte and its string at *at. 1: done; 0: not all here yet. */
static int take_string(const unsigned char *buf, size_t len, size_t *at, char *out, size_t size)
{
	if (*at >= len)
		return 0;
	size_t n = buf[*at];
	if (*at + 1 + n > len)
		return 0;
	if (out) {
		size_t k = n < size - 1 ? n : size - 1;
		memcpy(out, buf + *at + 1, k);
		out[k] = 0;
	}
	*at += 1 + n;
	return 1;
}

/* 1: a whole request (and r filled); 0: not all of it has come yet; -1: nonsense.
 * A NUL inside the name or password is nonsense too. */
int greeter_parse(const unsigned char *buf, size_t len, Request *r)
{
	size_t at = 0;
	memset(r, 0, sizeof *r);
	r->action = ACT_LOGIN;
	if (!take_string(buf, len, &at, r->name, sizeof r->name))
		return 0;
	if (strlen(r->name) != buf[0])
		return -1;
	size_t pass_at = at;
	if (!take_string(buf, len, &at, r->password, sizeof r->password))
		return 0;
	if (strlen(r->password) != buf[pass_at])
		return -1;
	for (int extensions = 0;; extensions++) {
		if (at >= len)
			return 0;
		int code = buf[at++];
		if (code == 0)
			break;
		if (extensions >= 8 || (code != 1 && code != ACT_RESTART && code != ACT_SHUT_DOWN && code != ACT_SLEEP))
			return -1;
		char text[256];
		if (!take_string(buf, len, &at, text, sizeof text))
			return 0;
		if (code == 1)
			r->basic = !strcmp(text, "basic");
		else
			r->action = code;
	}
	if (at != len)
		return -1;            /* more than one request at once: g4-login never does that */
	if (r->action == ACT_LOGIN && !r->name[0])
		return -1;
	return 1;
}
