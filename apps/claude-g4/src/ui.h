/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Terminal colours and small display helpers. */
#ifndef UI_H
#define UI_H

extern const char *C_RESET, *C_BOLD, *C_DIM, *C_ITALIC, *C_RED, *C_GREEN, *C_YELLOW, *C_BLUE, *C_CYAN;

void ui_init(void); /* colours only on a terminal, and never with NO_COLOR set */
/* Print text line by line with a prefix, at most max_lines, then how many more. */
void ui_lines(const char *text, const char *prefix, const char *color, int max_lines);
int ui_count_lines(const char *text);

#endif
