/* SPDX-License-Identifier: GPL-2.0-or-later */
/* glassstate: what a program using g4glass.h makes of glass now: "on" or "off" (for
 * scripts/tests/compositor-glass.sh). */
#include "../../shell/g4glass.h"
#include <stdio.h>

int main(int argc, char **argv)
{
	gtk_init(&argc, &argv);
	puts(g4_glass_ask() ? "on" : "off");
	return 0;
}
