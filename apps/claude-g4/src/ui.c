/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const char *C_RESET = "", *C_BOLD = "", *C_DIM = "", *C_ITALIC = "", *C_RED = "", *C_GREEN = "",
	   *C_YELLOW = "", *C_BLUE = "", *C_CYAN = "";

void ui_init(void)
{
	if (!isatty(STDOUT_FILENO) || getenv("NO_COLOR"))
		return;
	C_RESET = "\033[0m";
	C_BOLD = "\033[1m";
	C_DIM = "\033[2m";
	C_ITALIC = "\033[3m";
	C_RED = "\033[31m";
	C_GREEN = "\033[32m";
	C_YELLOW = "\033[33m";
	C_BLUE = "\033[34m";
	C_CYAN = "\033[36m";
}

int ui_count_lines(const char *s)
{
	int n = 0;
	for (const char *p = s; *p; p++)
		if (*p == '\n')
			n++;
	if (*s && s[strlen(s) - 1] != '\n')
		n++;
	return n;
}

void ui_lines(const char *text, const char *prefix, const char *color, int max_lines)
{
	int shown = 0;
	const char *p = text;
	while (*p) {
		if (shown == max_lines) {
			int rest = ui_count_lines(p);
			printf("%s%s... %d more line%s%s\n", C_DIM, prefix, rest, rest == 1 ? "" : "s", C_RESET);
			return;
		}
		const char *nl = strchr(p, '\n');
		int n = nl ? (int)(nl - p) : (int)strlen(p);
		printf("%s%s%.*s%s\n", color, prefix, n, p, C_RESET);
		shown++;
		if (!nl)
			break;
		p = nl + 1;
	}
}
